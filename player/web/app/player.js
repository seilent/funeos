import * as L from './link.js';
import * as codec from './codec.js';
import * as store from './store.js';
import { fold } from './auth.js';
import { hex } from './bytes.js';
import { Pages, SKIP_MS, revs } from './lib.js';
import { biquad } from './eq.js';
import { Stage, bass, crossfeed, makeup, rung, tube, volumeGain, width } from './sound.js';
import { INNER_MAX, BUSY } from './card.js';
import { Feed } from './feed/feed.js';

const SAMPLE_MS = L.C.webSampleMs;
export const MAX = L.C.playMaxTracks;
const KEEP = 5000;
const FULL = 'the browser queue is full';
const SAVED = 1;
const SAVED_KEYS = ['name', 'artist', 'album', 'durationMs', 'codec', 'n', 'origin', 'lib', 'pick', 'book', 'tome'];
export const PLAYS = 'the device is playing';
const RESTART_MS = 3000;
const MOVED = ['track', 'slot', 'queueRev', 'positionMs', 'playing'];
const GAIN_MB = 5100;
const VOL_S = 0.05;
const BASS = { on: 1, plus: 2 };
const SEEK_MS = 500;
const CUE_MS = 300;
const LATE_MS = 500;
const RAMPS = 64;
const BLEND_S = 0.05;
const VOL_STEP = 5;
const ART = 144;
const LIBRARY = ':library';
const BOOK = ':book:';
const PICK = ':through';
const FAVORITES = 'Playlists/favorites.m3u8';
const ROW_MAX = 3 * L.C.tlvHeaderBytes + 8 + 2 + 2;
export const SLEEPS = [15, 30, 45, 60, 90];

export function swap(o, out) {
  if (out)
    return o === 'favorites' ? FAVORITES : !o || o === PICK || o.startsWith(BOOK) ? '' : o;
  return o === FAVORITES ? 'favorites' : o || '';
}

export function originsOf(list) {
  const names = [''];
  const entry = list.map((x) => {
    const o = swap(x.origin, true);
    if (!names.includes(o))
      names.push(o);
    return names.indexOf(o);
  });
  return names.length > 1 ? { origins: names, entryOrigin: entry } : {};
}

export function windowFrom(at, total, n = MAX) {
  return total === null || total === undefined ? at : Math.max(0, Math.min(at, total - n));
}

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
    this.seen = {};
    this.lostAt = 0;
    this.skipT = 0;
    this.seekT = 0;
    this.cueT = 0;
    this.play = null;
    this.lastId = 0;
    this.fadeS = 0;
    this.fading = null;
    this.far = false;
    this.ahead = false;
    this.gone = 0;
    this.kept = null;
    this.metaRow = null;
    this.ears = new Set();
    this.sleepT = 0;
    this.sleep = null;
    this.sleepAt = 0;
    this.taken = null;
    this.holding = false;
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
    this.songs = new Map();
    this.mix = null;
    this.warm = null;
    this.space = null;
    this.out = null;
    this.tap = null;
    this.vol = 1;
    this.wired = null;
    this.nodes = [];
    this.rg = 'off';
    this.tube = 'off';
    this.width = 'off';
    this.cross = 'off';
    this.bass = 0;
    this.lift = null;
    this.level = 'off';
    this.mode = 'off';
    this.pick = 'off';
    this.thru = null;
    this.thruAsk = null;
    this.thruKey = null;
    this.thruStale = null;
    this.waitThru = false;
    this.waitAuto = true;
    this.load = null;
    this.more = false;
    this.head = null;
    this.tail = null;
    this.put = null;
    this.front = 0;
    this.era = 0;
    this.user = '';
    this.feeds = new Map();
    this.audio = this.make();
    this.spare = this.make();
    app.on('STATE', (s) => this.state(s));
    app.on('WEB_REMOTE', (b) => this.remote(b));
    app.on('WEB_PLAY_END', (b) => this.ousted(b.playId));
    app.on('SETTINGS', (b) => {
      this.rg = setting(b.text, 'replaygain');
      this.tube = setting(b.text, 'tube');
      this.width = setting(b.text, 'stereoWidth');
      this.cross = setting(b.text, 'crossfeed');
      this.bass = BASS[setting(b.text, 'fbass')] || 0;
      this.fadeS = +setting(b.text, 'crossfade') || 0;
      this.goOn(setting(b.text, 'playThrough'), setting(b.text, 'throughPick'));
      this.regain();
      this.shape();
      const level = setting(b.text, 'normalization');
      const p = this.pre;
      if (level !== this.level || p && !p.dead && p.joined !== this.joins(p.row, p.rep)) {
        this.level = level;
        this.dropPre();
        this.prefetch();
      } else {
        this.through();
      }
    });
    app.eq.on(() => this.wire());
    app.on('lost', (why) => {
      this.gone = 0;
      if (this.play)
        this.lostAt = Date.now();
      this.unplayable.clear();
      const r = this.row();
      if (!why)
        this.kept = null;
      else if (this.play && !this.holding && r)
        this.kept = { row: r, ms: this.position(), playing: !this.audio.paused, s: this.seen };
      this.metaRow = undefined;
      this.stop('lost');
    });
    const first = app.on('authed', (r) => {
      first();
      this.restore(fold(r.user || ''));
    });
    app.on('authed', (r) => {
      const user = fold(r.user || '');
      if (this.user && this.user !== user)
        this.clear();
      this.user = user;
    });
    document.addEventListener('visibilitychange', () => {
      if (document.hidden)
        this.save();
    });
    addEventListener('pagehide', () => {
      if (this.row())
        this.kept = { row: this.row(), ms: this.position(), playing: false, s: this.seen };
      this.stop('page left');
      this.save();
    });
    const ms = navigator.mediaSession;
    if (ms) {
      const t = app.transport;
      const acts = {
        play: () => {
          if (!this.play || this.audio.paused)
            t.send('toggle');
        },
        pause: () => {
          if (this.play && !this.audio.paused)
            t.send('toggle');
        },
        previoustrack: () => t.send('prev'),
        nexttrack: () => t.send('next'),
        seekto: (d) => t.send('seek', { seekMs: Math.round(d.seekTime * 1000) }),
      };
      for (const [name, fn] of Object.entries(acts))
        ms.setActionHandler(name, (d) => {
          if (this.app.browser())
            fn(d);
        });
      const again = () => {
        this.metaRow = undefined;
        this.meta();
      };
      app.music.art.on(again);
      app.on('authed', again);
    }
  }

  make() {
    const a = new Audio();
    a.preload = 'auto';
    const mine = (fn) => () => {
      if (a === this.audio)
        fn();
    };
    a.addEventListener('pause', mine(() => {
      if (this.fading) {
        this.fading.a.pause();
        this.ctx.suspend().catch(() => {});
      }
      if (this.ahead)
        this.regain();
      this.sample(!!this.seekT);
      this.changed();
    }));
    a.addEventListener('play', mine(() => {
      if (this.fading && this.fading.a.paused && !this.fading.a.ended) {
        this.ctx.resume().catch(() => {});
        this.fading.a.play().catch(() => {});
      }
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
    a.addEventListener('progress', mine(() => {
      this.idle = false;
    }));
    a.addEventListener('suspend', mine(() => {
      this.idle = true;
      this.led();
    }));
    a.addEventListener('canplaythrough', mine(() => this.led()));
    a.addEventListener('error', () => this.failed(a));
    return a;
  }

  led() {
    if (this.waitLead && this.lead()) {
      this.waitLead = false;
      this.prefetch();
    }
  }

  failed(a) {
    if (a === this.audio)
      this.broke();
    else if (this.fading)
      this.faded();
    else if (this.pre)
      this.pre.dead = true;
  }

  source(a, rep, at) {
    if (codec.fed(rep.mime, a))
      this.feeds.set(a, new Feed(a, this.song(a, rep, at)));
    else
      a.src = this.url(rep, at);
  }

  song(a, rep, at) {
    const next = () => !!this.pre && this.pre.rep === rep;
    return {
      url: '/s/' + hex(rep.stream),
      kind: codec.fed(rep.mime, a),
      from: ((rep.beginMs || 0) + (at || 0)) / 1000,
      until: (rep.endMs || 0) / 1000,
      dur: ((rep.beginMs || 0) + (rep.durationMs || 0)) / 1000,
      led: () => {
        if (a === this.audio && !next())
          this.led();
      },
      lost: () => {
        if (next() && this.pre.joined) {
          this.pre.dead = true;
          this.feeds.get(a).cut();
        } else {
          this.failed(a);
        }
      },
      none: () => this.silent(a, next()),
      ahead: () => a !== this.audio || next(),
      plain: () => this.unfed(next() ? this.spare : a, rep, at),
      apart: () => {
        rep.alone = true;
        this.pre.joined = false;
        this.source(this.spare, rep);
      },
    };
  }

  unfed(a, rep, at) {
    rep.plain = true;
    if (a === this.spare && this.pre && this.pre.joined) {
      this.pre.joined = false;
      this.feeds.get(this.audio).cut();
    }
    const runs = !a.paused;
    this.blank(a);
    a.src = this.url(rep, at);
    if (at)
      a.currentTime = ((rep.beginMs || 0) + at) / 1000;
    if (runs)
      a.play().catch((e) => this.refused(e));
  }

  joins(row, rep) {
    const f = this.feeds.get(this.audio);
    const kind = codec.fed(rep.mime, this.audio);
    return !!f && !!kind && !rep.plain && !rep.alone && f.takes(kind) && !this.fades(row, rep);
  }

  fades(row, rep) {
    const ms = this.fadeS * 1000;
    return ms > 0 && !!this.ctx && !rep.continues && row !== this.row() && (rep.channels || 2) === this.play.channels &&
      Math.min(this.play.dur, rep.durationMs || 0) >= 2 * ms;
  }

  refuse(r) {
    r.off = true;
    r.why = 'not playable here';
    this.unplayable.add(r.first);
  }

  silent(a, next) {
    if (a === this.audio && !next) {
      this.refuse(this.row());
      this.advance();
    } else if (this.pre) {
      this.refuse(this.pre.row);
      this.dropPre();
      this.prefetch();
      this.changed();
    }
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  changed() {
    this.meta();
    for (const fn of this.ears)
      fn();
  }

  meta() {
    const ms = navigator.mediaSession;
    if (!ms)
      return;
    const r = this.app.browser() ? this.row() : null;
    if (r !== this.metaRow) {
      this.metaRow = r;
      const jumps = r && r.tome ? { seekbackward: -1, seekforward: 1 } : { seekbackward: 0, seekforward: 0 };
      for (const [name, dir] of Object.entries(jumps))
        ms.setActionHandler(name, dir ? (d) => {
          if (this.app.browser())
            this.app.transport.send('skip', { skipMs: dir * (d.seekOffset ? d.seekOffset * 1000 : SKIP_MS) });
        } : null);
      const tags = r ? { title: r.name || '', artist: r.artist || '', album: r.album || '' } : null;
      ms.metadata = tags ? new MediaMetadata(tags) : null;
      if (!r && ms.setPositionState)
        ms.setPositionState();
      if (r)
        this.app.music.art.get(r.first, ART).then((url) => {
          if (url && this.metaRow === r)
            ms.metadata = new MediaMetadata(Object.assign({ artwork: [{ src: url, type: 'image/jpeg' }] }, tags));
        });
    }
    ms.playbackState = !r ? 'none' : this.play && !this.audio.paused ? 'playing' : 'paused';
    const d = this.duration();
    if (r && this.play && d > 0 && ms.setPositionState)
      ms.setPositionState({ duration: d / 1000, position: Math.min(this.position(), d) / 1000 });
  }

  active() {
    return !!this.play || !!this.asking || !!this.skipT || this.waitThru;
  }

  row() {
    return this.queue[this.at] || null;
  }

  tome() {
    const r = this.row();
    return (r && r.tome) || '';
  }

  blocked(r) {
    return !!r && (r.off || this.unplayable.has(r.first) || codec.blocked(r.codec, this.audio));
  }

  async playView(view, parent, start) {
    this.wake();
    const at = Math.max(0, start || 0);
    const p = new Pages(this.app, view, parent).pin();
    this.dropLoad();
    this.load = p;
    const lo = Math.floor(at / p.page) * p.page;
    let hi = lo;
    let list = [];
    do {
      hi += p.page;
      await p.range(lo, hi);
      list = this.numbered(p.rows, lo, hi - lo);
    } while (!p.gone && !p.error && !p.stale && hi < p.total && hi < at + KEEP &&
      list.every((r) => r.lib < at || this.blocked(r)));
    if (this.load !== p)
      return;
    this.load = null;
    if (this.holding || !this.app.browser()) {
      p.drop();
      return;
    }
    if (p.error || p.stale || !list.length) {
      p.drop();
      this.app.fail('play in browser', p.error || { why: p.stale ? 'the library changed' : 'nothing to play' });
      this.landed();
      return;
    }
    if (view === 'albumTracks' && list[0].book) {
      p.drop();
      await this.playBook(parent);
      return;
    }
    this.fits(p.total);
    const from = windowFrom(at, p.total, KEEP);
    const to = Math.min(p.total, from + KEEP);
    list = list.filter((r) => r.lib >= from && r.lib < to);
    this.playRows(list, Math.max(0, list.findIndex((r) => r.lib === at)), origin(view, parent));
    const mine = this.queue.slice().sort((a, b) => a.n - b.n);
    this.load = p;
    this.more = hi < to;
    this.head = mine[0];
    this.tail = mine[mine.length - 1];
    await p.range(hi, to);
    if (this.load !== p)
      return;
    this.more = false;
    const org = origin(view, parent);
    this.merge(this.numbered(p.rows, hi, to - hi), this.tail, org, false);
    await p.range(from, lo);
    if (this.load !== p)
      return;
    this.merge(this.numbered(p.rows, from, lo - from), this.head, org, true);
    this.dropLoad();
    if (p.error || p.stale)
      this.app.fail('play in browser', p.error || { why: 'the library changed' });
    this.landed();
  }

  async playBook(key, from, how = {}) {
    this.wake();
    this.dropLoad();
    const p = new Pages(this.app, 'albumTracks', key).pin();
    this.load = p;
    await p.all();
    if (this.load !== p)
      return false;
    this.load = null;
    p.drop();
    if ((this.holding && !how.own) || (!how.own && !this.app.browser()))
      return false;
    if (p.error || p.stale || !p.rows.length)
      throw p.error || { why: p.stale ? 'the library changed' : 'nothing to play' };
    this.dropThru();
    this.taken = null;
    const spot = p.rows.findIndex((r) => r.spotMs !== undefined);
    const whole = !!p.rows[0].book;
    const book = this.fresh(this.numbered(p.rows, 0, p.rows.length), '').map((r) => Object.assign(r, whole ? { tome: key } : {}));
    this.queue = [...book, ...(how.rest || []).map((r) => Object.assign(r, { n: this.made++ }))];
    this.fails = 0;
    const at = whole ? Math.max(0, spot) : how.plain || 0;
    return this.go(from === undefined ? at : from, Object.assign({}, how, { handoff: whole && from === undefined }));
  }

  resume() {
    const r = this.row() || this.queue[0];
    if (!r || !r.tome)
      return this.go(Math.max(0, this.at));
    return this.playBook(r.tome, undefined, { plain: r.lib, rest: this.queue.filter((x) => x.tome !== r.tome) })
      .catch((e) => this.app.fail('play in browser', e));
  }

  dropLoad() {
    const p = this.load;
    this.load = null;
    this.more = false;
    this.head = null;
    this.tail = null;
    this.put = null;
    if (p)
      p.drop();
  }

  merge(rows, by, from, before) {
    const room = KEEP - this.queue.length;
    if (rows.length > room)
      this.app.fail('play in browser', { why: FULL });
    if (!rows.length || room <= 0) {
      this.landed();
      return;
    }
    const list = this.fresh(before ? rows.slice(-room) : rows.slice(0, room), from);
    const r = this.row();
    const plain = this.queue.slice().sort((a, b) => a.n - b.n);
    const k = plain.indexOf(by);
    plain.splice(before ? Math.max(k, 0) : k < 0 ? plain.length : k + 1, 0, ...list);
    plain.forEach((x, i) => {
      x.n = i;
    });
    this.made = plain.length;
    this.taken = null;
    if (!this.shuffle) {
      this.queue = plain;
      this.at = r ? plain.indexOf(r) : -1;
      this.front += before ? list.length : 0;
    } else {
      this.queue = this.queue.slice();
      const lo = Math.min(Math.max(this.at + 2, this.queue.indexOf(this.put) + 1), this.queue.length);
      for (const x of list)
        this.queue.splice(lo + Math.floor(Math.random() * (this.queue.length - lo + 1)), 0, x);
    }
    this.landed();
  }

  landed() {
    if (this.waitThru && !this.thru && (!this.more || this.step(this.at, 1) >= 0)) {
      this.waitThru = false;
      this.advance(this.waitAuto);
      return;
    }
    this.prefetch();
    this.changed();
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

  fits(n) {
    if (n > KEEP)
      this.app.fail('play in browser', { why: 'only ' + KEEP + ' of ' + n + ' songs fit' });
  }

  playRows(rows, start, from) {
    this.fits(rows.length);
    this.dropLoad();
    this.dropThru();
    this.taken = null;
    let i = start || 0;
    const lo = windowFrom(i, rows.length, KEEP);
    const list = this.fresh(rows.slice(lo, lo + KEEP), from);
    i -= lo;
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
    const room = KEEP - this.queue.length;
    if (room <= 0) {
      this.app.fail('add to now playing', { why: FULL });
      return;
    }
    const p = new Pages(this.app, view, parent).pin();
    const era = this.era;
    const rows = await p.range(0, room);
    p.drop();
    if (era !== this.era)
      return;
    if (p.error || p.stale) {
      this.app.fail('add to now playing', p.error || { why: 'the library changed' });
      return;
    }
    const list = this.numbered(rows, 0, p.total);
    const book = view === 'albumTracks' && !this.queue.length && list.length && list[0].book;
    this.add(book ? list.map((r) => Object.assign(r, { tome: parent })) : list, origin(view, parent), p.total);
  }

  add(rows, from, total = rows.length) {
    const room = Math.max(0, KEEP - this.queue.length);
    if (total > room)
      this.app.fail('add to now playing', { why: FULL });
    const list = this.fresh(rows.slice(0, room), from);
    this.taken = null;
    if (!this.shuffle || this.tome() || (list[0] && list[0].tome))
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
    const room = Math.max(0, KEEP - this.queue.length);
    if (rows.length > room)
      this.app.fail('play next', { why: FULL });
    if (!room)
      return;
    const list = this.fresh(rows.slice(0, room), from);
    this.taken = null;
    const r = this.row();
    this.put = list[list.length - 1];
    if (r === this.tail)
      this.tail = this.put;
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

  saved() {
    return store.key(this.app.hello.webId) + '/play';
  }

  save() {
    if (!this.app.hello || !this.app.remembered)
      return;
    if (!this.queue.length) {
      this.forget();
      return;
    }
    const rows = this.queue.map((r) => Object.assign({ first: String(r.first) },
      Object.fromEntries(SAVED_KEYS.map((k) => [k, r[k]]))));
    const kept = JSON.stringify({ v: SAVED, user: this.user, rows, at: this.at, ms: this.position(),
      shuffle: this.shuffle, repeat: this.repeat });
    if (!store.save(this.saved(), kept, store.tab()))
      this.forget();
  }

  forget() {
    store.forget(this.saved(), store.tab());
  }

  restore(user) {
    if (this.queue.length)
      return;
    try {
      const o = JSON.parse(store.text(this.saved(), store.tab()));
      if (!o || o.v !== SAVED || o.user !== user) {
        this.forget();
        return;
      }
      this.queue = o.rows.map((r) => Object.assign(r, { first: BigInt(r.first) }));
      this.at = o.at;
      this.shuffle = o.shuffle;
      this.repeat = o.repeat;
      this.made = this.queue.reduce((m, r) => Math.max(m, r.n + 1), 0);
      if (o.ms && this.row())
        this.kept = { row: this.row(), ms: o.ms, playing: false, s: null };
    } catch (e) {
      this.queue = [];
      this.at = -1;
    }
    this.changed();
  }

  clear() {
    if (this.holding)
      return;
    this.dropLoad();
    this.era++;
    this.queue = [];
    this.at = -1;
    this.taken = null;
    this.fails = 0;
    this.waitPre = false;
    if (this.cut) {
      this.cut = false;
      this.app.shell.say('player', '');
    }
    this.stop();
  }

  async ask(r, auto, handoff, after) {
    for (;;) {
      const rev = (this.app.state || {}).snapRev;
      try {
        return await this.app.request('WEB_PLAY', { track: r.first, snapRev: rev, handoff: handoff || undefined,
          unasked: auto || undefined, after, book: !!r.tome || undefined });
      } catch (e) {
        if (e.code !== L.E.staleRev || (this.app.state || {}).snapRev === rev)
          throw e;
      }
    }
  }

  url(rep, at) {
    const begin = (rep.beginMs || 0) + (at || 0);
    const end = rep.endMs || 0;
    return '/s/' + hex(rep.stream) + (begin || end ? '#t=' + begin / 1000 + (end ? ',' + end / 1000 : '') : '');
  }

  blank(a) {
    const f = this.feeds.get(a);
    if (f)
      f.close();
    this.feeds.delete(a);
    a.pause();
    a.removeAttribute('src');
    a.load();
    a.currentTime = 0;
  }

  dropPre() {
    if (this.pre) {
      this.app.push('WEB_PLAY_END', { playId: this.pre.rep.playId });
      const { joined } = this.pre;
      this.pre = null;
      if (joined && this.feeds.has(this.audio))
        this.feeds.get(this.audio).cut();
      else
        this.blank(this.spare);
      if (this.ahead)
        this.regain();
    }
  }

  step(i, d) {
    const n = this.queue.length;
    for (let k = 1; k <= n; k++) {
      let j = i + d * k;
      if (j < 0 || j >= n) {
        if (this.repeat !== 'all' || this.tome() || (d > 0 && this.more))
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
    const f = this.feeds.get(a);
    if (f)
      return f.done;
    if (this.idle && a.readyState === a.HAVE_ENOUGH_DATA)
      return true;
    const b = a.buffered;
    for (let i = 0; i < b.length; i++)
      if (b.start(i) <= a.currentTime && a.currentTime <= b.end(i))
        return b.end(i) >= a.duration;
    return false;
  }

  async fetchNext() {
    if (this.holding || this.fading)
      return;
    const row = this.wanted();
    if (this.pre && this.pre.row === row && !this.pre.dead)
      return;
    this.dropPre();
    this.waitLead = !!row && !this.lead();
    if (!row || this.waitLead)
      return;
    let rep;
    const level = this.level;
    try {
      rep = await this.ask(row, true, undefined, this.row().first);
    } catch (e) {
      if (this.transient(e))
        this.waitPre = true;
      return;
    }
    const late = this.wanted() !== row || !!this.pre || !!this.fading;
    if (late || !this.lead()) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      this.waitLead = !late;
      return;
    }
    const joined = this.joins(row, rep);
    this.pre = { row, rep, joined, dead: level !== this.level };
    if (joined)
      this.feeds.get(this.audio).add(this.song(this.audio, rep));
    else
      this.source(this.spare, rep);
  }

  move(i, j) {
    const n = this.queue.length;
    if (this.holding || i === j || i < 0 || j < 0 || i >= n || j >= n)
      return;
    if (!this.shuffle)
      this.unedge(i);
    const [r] = this.queue.splice(i, 1);
    this.queue.splice(j, 0, r);
    this.taken = null;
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

  unedge(i) {
    const r = this.queue[i];
    if (r !== this.head && r !== this.tail)
      return;
    const plain = this.queue.slice().sort((a, b) => a.n - b.n);
    const k = plain.indexOf(r);
    if (r === this.head)
      this.head = plain[k + 1] || null;
    if (r === this.tail)
      this.tail = plain[k - 1] || null;
  }

  remove(i) {
    if (this.holding || i < 0 || i >= this.queue.length)
      return;
    this.unedge(i);
    const was = i === this.at;
    this.queue.splice(i, 1);
    this.taken = null;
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
      return PLAYS;
    if (e.why === 'receiver')
      return 'the device is busy as a receiver or USB DAC';
    if (e.why === 'another browser')
      return 'another browser is playing';
    return BUSY[e.why] || 'the device is busy';
  }

  async go(i, how = {}) {
    if (this.holding && !how.own)
      return false;
    this.wake();
    const from = how.join ? this.slip() : 0;
    if (how.over)
      this.leave();
    else if (!how.join)
      this.end();
    this.unskip();
    this.far = false;
    this.waitThru = false;
    this.cut = false;
    this.idle = false;
    if (how.own && this.blocked(this.queue[i]))
      throw { why: 'not playable here' };
    while (i < this.queue.length && this.blocked(this.queue[i]))
      i++;
    if (i >= this.queue.length) {
      this.at = -1;
      this.asking = null;
      this.dropPre();
      this.changed();
      return false;
    }
    this.at = i;
    const r = this.queue[i];
    const pre = this.pre && this.pre.row === r && !this.pre.dead ? this.pre : null;
    if (pre)
      this.pre = null;
    else
      this.dropPre();
    if (!r.tome)
      for (const x of this.queue)
        delete x.tome;
    let rep;
    this.asking = r;
    this.askHow = how;
    this.changed();
    try {
      rep = pre ? pre.rep : await this.ask(r, how.auto, how.handoff);
      if (rep.playId === this.gone)
        throw { code: L.E.busy, why: 'another browser' };
    } catch (e) {
      if (this.row() !== r || this.asking !== r)
        return false;
      this.asking = null;
      if (how.own) {
        this.changed();
        throw e;
      }
      if (e.code === L.E.badValue || e.code === L.E.notFound) {
        this.app.fail('play in browser', e);
        r.off = true;
        r.why = e.code === L.E.badValue ? 'not playable here' : e.why || 'refused';
        this.advance(!!how.auto);
        return false;
      }
      if (!this.transient(e))
        this.app.fail('play in browser', e);
      else if (e.why !== 'a newer play')
        this.app.shell.say('player', this.busy(e));
      if (e.why === 'another browser' && this.kept)
        this.kept.playing = false;
      this.changed();
      return false;
    }
    if (this.row() !== r || this.play || this.asking !== r) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre && !pre.joined)
        this.blank(this.spare);
      return false;
    }
    this.asking = null;
    if (how.handoff && r.tome && rep.handoffMs === undefined) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre && !pre.joined)
        this.blank(this.spare);
      if (how.again) {
        this.changed();
        const e = { why: 'book position can\'t be read', back: true };
        if (how.own)
          throw e;
        this.app.fail('play in browser', e);
        return false;
      }
      return this.playBook(r.tome, undefined, Object.assign({}, how,
        { again: true, rest: this.queue.filter((x) => x.tome !== r.tome) }));
    }
    const back = this.kept && this.kept.row === r ? this.kept.ms : 0;
    this.kept = null;
    if (this.audio.canPlayType(rep.mime || '') === '' && !codec.fed(rep.mime, this.audio)) {
      this.refuse(r);
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre)
        this.blank(this.spare);
      if (how.own) {
        this.changed();
        throw { why: 'not playable here', mime: true };
      }
      this.advance();
      return false;
    }
    const at = how.at || rep.handoffMs || back;
    const begin = from + (rep.beginMs || 0);
    const end = rep.endMs ? from + rep.endMs : 0;
    const loaded = !!pre && (!pre.joined || !!how.join);
    this.play = { id: rep.playId, begin, end, dur: rep.durationMs || 0, mime: rep.mime, gainTrack: rep.gainTrack || 0,
      gainAlbum: rep.gainAlbum || 0, untagged: !!rep.untagged, channels: rep.channels || 2, refTrack: rep.refTrack,
      refAlbum: rep.refAlbum, from: begin + at };
    this.sentAt = 0;
    if (pre && !pre.joined) {
      const old = this.audio;
      this.audio = this.spare;
      this.spare = old;
    }
    if (how.join && this.ahead)
      this.ahead = false;
    else
      this.regain();
    this.shape();
    if (!loaded)
      this.source(this.audio, rep, at);
    if (at)
      this.audio.currentTime = (begin + at) / 1000;
    if (!how.paused && !how.join) {
      const p = this.play;
      this.audio.play().then(() => {
        this.fails = 0;
        if (this.play === p && this.audio.currentTime * 1000 < p.from - 500)
          this.audio.currentTime = p.from / 1000;
      }, (e) => this.refused(e));
    }
    if (how.over)
      this.blend(how.over / 1000);
    this.changed();
    this.prefetch();
    return true;
  }

  position() {
    if (!this.play)
      return this.kept && this.kept.row === this.row() ? this.kept.ms : 0;
    const t = this.audio.readyState ? this.audio.currentTime * 1000 : this.play.from;
    return Math.max(0, Math.round(t - this.play.begin));
  }

  duration() {
    if (!this.play)
      return this.kept && this.kept.row === this.row() ? this.kept.row.durationMs || 0 : 0;
    if (this.play.dur)
      return this.play.dur;
    const d = this.audio.duration;
    return Number.isFinite(d) ? Math.round(d * 1000 - this.play.begin) : 0;
  }

  sample(seek) {
    if (!this.play)
      return;
    this.sentAt = Date.now();
    this.app.push('WEB_PLAYED', { playId: this.play.id, positionMs: this.position(), playing: !this.audio.paused,
      seek: !!seek, shuffle: this.shuffle && !this.tome(), repeat: this.repeat === 'all' && !this.tome() ? 'all' : 'off',
      volumePct: Math.round(this.vol * 100) });
    this.meta();
  }

  ousted(id) {
    this.gone = id;
    if (this.pre && this.pre.rep.playId === id)
      this.dropPre();
    if (!this.play || this.play.id !== id)
      return;
    const kept = { row: this.row(), ms: this.position(), playing: false, s: this.seen };
    this.stop();
    this.kept = kept;
    this.app.shell.say('player', this.busy({ why: 'another browser' }));
    this.changed();
  }

  remote(b) {
    const mine = !!this.play && b.playId === this.play.id;
    const swap = (!!this.asking || (!!this.play && !this.sentAt)) && b.playId === this.lastId;
    if (!(mine || swap) || !this.app.browser())
      return;
    const t = this.app.transport;
    if (b.cmd === 'shuffle')
      t.send('shuffle', { on: !!b.on });
    else if (b.cmd === 'repeat')
      t.send('repeat', { repeat: b.repeat === 'all' ? 'all' : 'off' });
    else if (b.cmd === 'seek')
      t.send('seek', { seekMs: b.seekMs || 0 });
    else if (b.cmd === 'toggle' || b.cmd === 'next' || b.cmd === 'prev')
      t.send(b.cmd);
    else if ((b.cmd === 'play' || b.cmd === 'pause') && this.audio.paused === (b.cmd === 'play'))
      t.send('toggle');
    else if (!b.cmd && b.volumeStep)
      t.setVolume((t.st.volumePct || 0) + b.volumeStep * VOL_STEP);
  }

  refused(e) {
    if (this.audio.error)
      this.broke();
    else if (e && e.name === 'NotAllowedError')
      this.app.fail('play in browser', { why: 'press play to start' });
    this.changed();
  }

  left() {
    const p = this.play;
    const all = this.audio.duration * 1000;
    return (p.end || (Number.isFinite(all) ? all : p.begin + p.dur)) - this.audio.currentTime * 1000;
  }

  overlap() {
    const p = this.pre;
    const ready = !!p && !p.dead && !p.joined && p.rep.playId !== this.gone && p.row === this.wanted() &&
      !this.fading && !!this.ctx && this.ctx.state === 'running' &&
      this.spare.readyState >= this.spare.HAVE_FUTURE_DATA;
    return ready && this.fades(p.row, p.rep) ? this.fadeS * 1000 : 0;
  }

  join() {
    const p = this.pre;
    const at = p && p.joined && !p.dead && p.row === this.wanted() ? this.feeds.get(this.audio).join : null;
    return at === null ? Infinity : (at - this.audio.currentTime) * 1000;
  }

  raise(ms) {
    if (this.ahead || !this.ctx)
      return;
    this.ahead = true;
    this.songs.get(this.audio).song.gain.setValueAtTime(this.gainOf(this.pre.rep), this.ctx.currentTime + ms / 1000);
  }

  time() {
    if (this.play) {
      const left = this.left();
      const over = this.overlap();
      const runs = !this.audio.paused && !this.seekT;
      this.far = this.far || left > this.fadeS * 1000;
      if (over && runs && this.far && left <= over && left > over - LATE_MS) {
        this.sample(false);
        this.go(this.step(this.at, 1), { auto: true, over: left });
        return;
      }
      const join = this.join();
      if (join <= 1) {
        this.sample(false);
        this.go(this.step(this.at, 1), { auto: true, join: true });
        return;
      }
      if (join < CUE_MS && !this.audio.paused)
        this.raise(join);
      if (this.play.end && left <= 1 && join === Infinity) {
        this.audio.pause();
        this.ended();
        return;
      }
      const cue = over && left > over ? left - over : join < CUE_MS ? join : this.play.end ? left : CUE_MS;
      if (cue < CUE_MS && !this.cueT && !this.audio.paused)
        this.cueT = setTimeout(() => {
          this.cueT = 0;
          this.time();
        }, cue);
    }
    if (this.play && !this.seekT && Date.now() - this.sentAt >= SAMPLE_MS)
      this.sample(false);
  }

  ended() {
    if (!this.play)
      return;
    this.sample(false);
    this.judge();
    if (this.sleep === 'track') {
      this.stop('sleep');
      this.setSleep(null);
      return;
    }
    this.fails = 0;
    if (this.thru && this.step(this.at, 1) < 0) {
      this.end();
      this.waitThru = true;
      this.waitAuto = true;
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

  judge() {
    const f = this.feeds.get(this.audio);
    if (f && f.why)
      this.refuse(this.row());
  }

  later() {
    this.skipT = setTimeout(() => {
      this.skipT = 0;
      if (this.holding)
        return;
      if ((this.app.state || {}).playing) {
        this.changed();
      } else if (this.thru && this.step(this.at, 1) < 0) {
        this.waitThru = true;
        this.waitAuto = true;
        this.changed();
      } else {
        this.advance();
      }
    }, L.C.pushGateMs);
  }

  advance(auto = true) {
    const j = this.step(this.at, 1);
    if (j < 0 && this.more) {
      this.end();
      this.waitThru = true;
      this.waitAuto = auto;
      this.changed();
      return;
    }
    this.go(j < 0 ? this.queue.length : j, { auto });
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
    this.app.shell.say('player', 'playback stopped');
    this.changed();
  }

  unskip() {
    clearTimeout(this.skipT);
    this.skipT = 0;
  }

  slip() {
    this.app.push('WEB_PLAY_END', { playId: this.play.id });
    this.lastId = this.play.id;
    this.play = null;
    clearTimeout(this.seekT);
    clearTimeout(this.cueT);
    this.seekT = 0;
    this.cueT = 0;
    return this.feeds.get(this.audio).turn() * 1000;
  }

  leave() {
    this.judge();
    this.fading = { a: this.audio, play: this.play, s: 1, until: 0, timer: 0 };
    this.lastId = this.play.id;
    this.play = null;
    clearTimeout(this.cueT);
    this.cueT = 0;
  }

  blend(s) {
    const f = this.fading;
    const t = this.ctx.currentTime;
    f.s = s;
    f.until = t + s;
    for (const [a, wave] of [[f.a, Math.cos], [this.audio, Math.sin]]) {
      const g = this.songs.get(a).fade.gain;
      g.setValueAtTime(wave(0), t);
      for (let i = 1; i <= RAMPS; i++)
        g.linearRampToValueAtTime(wave(i / RAMPS * Math.PI / 2), t + s * i / RAMPS);
    }
    this.turn();
  }

  turn() {
    const s = this.fading.until - this.ctx.currentTime;
    if (s <= 0)
      this.faded();
    else
      this.fading.timer = setTimeout(() => this.turn(), Math.max(CUE_MS / 3, s * 1000));
  }

  faded() {
    this.unfade();
    this.shape();
    this.prefetch();
  }

  unfade() {
    const f = this.fading;
    if (!f)
      return;
    this.fading = null;
    clearTimeout(f.timer);
    this.app.push('WEB_PLAY_END', { playId: f.play.id });
    this.blank(f.a);
    const t = this.ctx.currentTime;
    const v = Math.sin(Math.PI / 2 * (1 - Math.max(0, f.until - t) / f.s));
    for (const a of [this.audio, this.spare]) {
      const g = this.songs.get(a).fade.gain;
      g.cancelScheduledValues(0);
      g.setValueAtTime(a === f.a ? 1 : v, t);
      g.linearRampToValueAtTime(1, t + BLEND_S);
    }
    this.ctx.resume().catch(() => {});
  }

  end() {
    this.unfade();
    if (this.play) {
      this.app.push('WEB_PLAY_END', { playId: this.play.id });
      this.lastId = this.play.id;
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
    if (!this.play) {
      if (this.kept && this.kept.row === this.row())
        this.kept.ms = 0;
      return;
    }
    this.sample(false);
    this.jump(this.play.begin);
  }

  jump(ms) {
    if (this.fading)
      this.faded();
    if (this.ahead)
      this.regain();
    this.far = false;
    const end = this.pre && this.pre.joined ? this.feeds.get(this.audio).join : null;
    if (end !== null)
      ms = Math.min(ms, end * 1000);
    this.play.from = ms;
    this.audio.currentTime = ms / 1000;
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
      else if (this.more)
        this.advance(false);
    } else if (name === 'prev') {
      const j = this.position() >= RESTART_MS ? -1 : this.step(this.at, -1);
      if (j >= 0)
        this.go(j);
      else
        this.seekStart();
    } else if (name === 'seek') {
      if (!this.play && this.kept && this.kept.row === this.row())
        this.kept.ms = extra.seekMs;
      if (this.play) {
        if (!this.seekT)
          this.sample(false);
        clearTimeout(this.seekT);
        this.seekT = setTimeout(() => {
          this.seekT = 0;
          this.sample(true);
        }, SEEK_MS);
        this.jump(this.play.begin + extra.seekMs);
      }
      return;
    } else if (name === 'skip') {
      this.skip(extra.skipMs);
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

  skip(ms) {
    if (!this.play)
      return;
    let i = this.at;
    let to = this.position() + ms;
    let d = this.duration();
    const key = this.tome();
    const ours = (j) => !!key && !!this.queue[j] && this.queue[j].tome === key;
    while (to < 0 && ours(i - 1) && this.queue[i - 1].durationMs) {
      d = this.queue[--i].durationMs;
      to += d;
    }
    while (d && to >= d && ours(i + 1)) {
      to -= d;
      d = this.queue[++i].durationMs || 0;
    }
    to = Math.max(0, d ? Math.min(to, d) : to);
    if (i === this.at)
      this.cmd('seek', { seekMs: to });
    else
      this.go(i, { at: to, paused: this.audio.paused });
  }

  setShuffle(on) {
    if (on === this.shuffle || this.tome())
      return;
    this.shuffle = on;
    this.taken = null;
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
    this.sample(false);
  }

  setRepeat(v) {
    if (this.tome())
      return;
    this.repeat = v === 'all' ? 'all' : 'off';
    this.prefetch();
    this.changed();
    this.sample(false);
  }

  wake() {
    for (const a of [this.audio, this.spare])
      if (!a.getAttribute('src')) {
        a.play().catch(() => {});
        a.pause();
      }
    if (this.ctx) {
      if (this.ctx.state === 'suspended')
        this.ctx.resume().catch(() => {});
      return;
    }
    if (!globalThis.AudioContext)
      return;
    this.ctx = new AudioContext();
    this.mix = this.ctx.createGain();
    this.mix.channelCount = 2;
    this.mix.channelCountMode = 'explicit';
    this.warm = new Stage(this.ctx);
    this.mix.connect(this.warm.in);
    this.out = this.ctx.createGain();
    this.out.gain.value = volumeGain(this.shown());
    this.out.connect(this.ctx.destination);
    this.space = new Stage(this.ctx);
    this.space.out.connect(this.out);
    for (const a of [this.audio, this.spare]) {
      const song = this.ctx.createGain();
      const fade = this.ctx.createGain();
      this.ctx.createMediaElementSource(a).connect(song);
      song.connect(fade);
      fade.connect(this.mix);
      this.songs.set(a, { song, fade });
    }
    this.regain();
    this.shape();
    this.wire();
  }

  ear() {
    if (this.ctx && !this.tap) {
      this.tap = this.ctx.createAnalyser();
      this.tap.fftSize = 4096;
      this.tap.smoothingTimeConstant = 0;
      this.space.out.connect(this.tap);
    }
    return this.tap;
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
    this.warm.out.disconnect();
    for (const n of this.nodes)
      n.disconnect();
    this.nodes = nodes;
    let at = this.warm.out;
    for (const n of [...nodes, this.space.in]) {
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

  goOn(mode, pick) {
    const same = mode === this.mode && (pick === this.pick || mode !== 'playlist');
    this.mode = mode;
    this.pick = pick;
    if (same)
      return;
    this.thruKey = null;
    this.thruStale = null;
    if (!this.thru)
      return;
    this.thru.drop();
    this.thru = null;
    if (mode !== 'off')
      this.thruAsk();
    else
      this.landed();
  }

  through() {
    const r = this.row();
    const want = Math.min(MAX, KEEP - (this.queue.length - this.at));
    if (this.holding || !this.play || this.audio.paused || this.thru || this.more || this.repeat !== 'off' ||
      this.sleep === 'track' || this.mode === 'off' || !r || r.tome || this.thruKey === r || want <= 0 ||
      this.step(this.at, 1) >= 0)
      return;
    const last = this.last();
    if (this.thruStale === revOf(this.app) + ' ' + last.first)
      return;
    const ask = () => {
      const mode = this.mode;
      const held = this.queue.some((x) => x.origin === LIBRARY);
      const more = mode === 'library' && last.origin === LIBRARY && last.lib !== undefined;
      const from = more ? last.lib + 1 : 0;
      const sent = revOf(this.app);
      const list = last.origin === PICK && last.pick !== this.pick ? '' : last.origin;
      const p = (more ? new Pages(this.app, 'songs', '') :
        new Pages(this.app, 'through', last.first + '\n' + list + (held ? '\n' + LIBRARY : ''))).pin();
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
              this.advance(this.waitAuto);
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
          this.advance(this.waitAuto);
          return;
        }
        this.prefetch();
        this.changed();
      });
    };
    this.thruAsk = ask;
    ask();
  }

  land(rows, from) {
    if (!rows.length)
      return;
    const over = rows.length - (KEEP - this.queue.length);
    if (over > 0) {
      const cut = Math.min(this.at, over);
      this.queue = this.queue.slice(cut);
      this.at -= cut;
    }
    const block = this.fresh(rows.slice(0, KEEP - this.queue.length), from);
    for (const r of block)
      r.pick = this.pick;
    this.taken = null;
    this.queue.push(...(this.shuffle ? mix(block, 0) : block));
  }

  replayMb(p = this.play) {
    const mb = !p ? 0 : p.untagged || this.rg === 'track' ? p.gainTrack : this.rg === 'album' ? p.gainAlbum : 0;
    return Math.max(-GAIN_MB, Math.min(GAIN_MB, mb || 0));
  }

  gainOf(p) {
    return 10 ** (this.replayMb(p) / 2000);
  }

  regain() {
    if (!this.ctx)
      return;
    const at = [[this.audio, this.play]];
    if (this.fading)
      at.push([this.fading.a, this.fading.play]);
    this.ahead = false;
    for (const [a, p] of at) {
      const { gain } = this.songs.get(a).song;
      gain.cancelScheduledValues(0);
      gain.setValueAtTime(this.gainOf(p), this.ctx.currentTime);
    }
  }

  shape() {
    if (!this.ctx)
      return;
    const at = (p) => rung(this.tube, p || {}, this.rg, this.replayMb(p));
    const step = this.fading ? Math.min(at(this.play), at(this.fading.play)) : at(this.play);
    this.warm.set(step < 0 ? '' : String(step), () => step < 0 ? [] : [tube(this.ctx, step)]);
    const parts = [];
    const pair = !this.play || this.play.channels === 2;
    if (this.width !== 'off' && pair)
      parts.push([this.width, () => width(this.ctx, +this.width)]);
    if (this.cross !== 'off' && pair)
      parts.push([this.cross, () => crossfeed(this.ctx, this.cross)]);
    if (this.bass)
      parts.push(['bass ' + this.bass, () => {
        const part = bass(this.ctx, this.bass, makeup(this.shown(), this.bass));
        this.lift = part.out.gain;
        return part;
      }]);
    this.space.set(parts.map((p) => p[0]).join(' '), () => {
      this.lift = null;
      return parts.map((p) => p[1]());
    });
  }

  shown() {
    return Math.round(this.vol * 100);
  }

  volume(pct) {
    this.vol = Math.max(0, Math.min(1, pct / 100));
    if (this.ctx)
      this.out.gain.setTargetAtTime(volumeGain(this.shown()), this.ctx.currentTime, VOL_S);
    if (this.lift)
      this.lift.setTargetAtTime(makeup(this.shown(), this.bass), this.ctx.currentTime, VOL_S);
    this.sample(false);
  }

  setSleep(v) {
    clearTimeout(this.sleepT);
    this.sleep = v;
    this.sleepAt = typeof v === 'number' ? Date.now() + v * 60000 : 0;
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
    const moved = this.kept && this.kept.row && this.kept.row.tome ? ['queueRev', 'playing'] : MOVED;
    if (this.kept && this.kept.s && moved.some((f) => s[f] !== this.kept.s[f]))
      this.kept = null;
    this.seen = Object.fromEntries(MOVED.map((f) => [f, s[f]]));
    if (this.kept && !this.kept.s)
      this.kept.s = this.seen;
    if (s.playing && !this.holding && (this.play || this.cut || this.pre || this.skipT || this.thru || this.waitThru)) {
      this.end();
      this.unskip();
      this.dropThru();
      this.dropPre();
      this.cut = false;
      this.app.shell.say('player', '');
      this.changed();
    } else if (!s.playing && !this.cut) {
      this.app.shell.say('player', '');
    }
    if (s.playing) {
      this.kept = null;
      return;
    }
    const k = this.kept;
    if (this.resumes() && !this.play && !this.asking && !this.holding && this.app.browser()) {
      const i = this.queue.indexOf(k.row);
      if (i < 0)
        this.kept = null;
      else
        this.go(i, { auto: true });
    }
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

  resumes() {
    const h = this.app.hello || {};
    const k = this.kept;
    return !!k && k.playing && Date.now() - this.lostAt <= (h.idleMs || L.C.keepaliveIdleMs) * L.C.deadIntervals;
  }

  next() {
    return new Promise((done) => {
      const offs = [];
      const end = (s) => {
        for (const off of offs)
          off();
        done(s);
      };
      const t = setTimeout(() => end(null), L.C.stateIntervalMs * L.C.deadIntervals);
      offs.push(() => clearTimeout(t), this.app.on('STATE', end), this.app.on('lost', () => end(null)));
    });
  }

  async pageQueue(s) {
    const from = windowFrom(s.slot || 0, s.slots);
    const to = Math.min(s.slots, from + MAX);
    const got = new Map();
    const off = this.app.on('QUEUE', (b) => {
      if (b.rev === s.queueRev)
        (b.item || []).forEach((it, k) => got.set((b.offset || 0) + k, it));
    });
    try {
      for (let at = from; at < to;) {
        await this.app.request('QUEUE_OP', { cmd: 'page', rev: s.queueRev, offset: at, count: to - at });
        const was = at;
        while (at < to && got.has(at))
          at++;
        if (at === was)
          throw { why: 'now playing did not load' };
      }
    } finally {
      off();
    }
    const items = [];
    for (let k = from; k < to; k++)
      items.push(Object.assign({ slot: k }, got.get(k)));
    return items;
  }

  async toBrowser() {
    const s0 = this.app.state || {};
    if (s0.source === 'phone' || s0.service || s0.phoneFile !== undefined)
      throw { why: 'plays only on the device' };
    if (!s0.track || !s0.slots)
      return false;
    const kept = { queue: this.queue, at: this.at, shuffle: this.shuffle, repeat: this.repeat, made: this.made,
      taken: this.taken };
    const playing = !!s0.playing;
    this.holding = true;
    this.unskip();
    this.dropLoad();
    this.dropThru();
    this.dropPre();
    this.end();
    this.asking = null;
    try {
      for (let again = 1; ; again--) {
        const s = this.app.state || {};
        const st = s;
        const moved = () => {
          const n = this.app.state || {};
          return n.slot !== st.slot || n.queueRev !== st.queueRev;
        };
        let items;
        try {
          items = await this.pageQueue(s);
        } catch (e) {
          if (again && (e.code === L.E.staleRev || moved()))
            continue;
          throw e;
        }
        if (again && moved())
          continue;
        const rows = [];
        let at = -1;
        for (const it of items) {
          if (it.track === undefined || it.service || it.phoneFile !== undefined)
            continue;
          if (it.slot === s.slot)
            at = rows.length;
          rows.push({ first: it.track, name: it.title || '', artist: (it.artists || []).join(', '),
            album: it.album || '', durationMs: it.durationMs, book: it.book, n: it.row || 0, origin: swap(it.origin, false),
            slot: it.slot });
        }
        if (at < 0)
          throw { why: 'plays only on the device' };
        if (rows[at].book && rows[at].origin.startsWith(BOOK)) {
          const rest = rows.filter((x) => !x.origin.startsWith(BOOK));
          if (!await this.playBook(String(s.track), undefined, { own: true, paused: !playing, rest }))
            throw { why: 'the song changed' };
          this.takeSleep();
          return true;
        }
        this.queue = rows;
        this.at = at;
        this.shuffle = !!s.shuffle;
        this.repeat = s.repeat === 'all' ? 'all' : 'off';
        this.made = rows.reduce((m, r) => Math.max(m, r.n + 1), 0);
        this.taken = { rev: s.queueRev };
        this.fails = 0;
        if (!await this.go(at, { own: true, handoff: true, paused: !playing }))
          throw { why: 'the song changed' };
        if (again && moved()) {
          this.end();
          continue;
        }
        this.takeSleep();
        return true;
      }
    } catch (e) {
      if ((e.mime || e.back) && playing)
        this.app.request('TRANSPORT', { cmd: 'play' }).catch((x) => this.app.fail('play', x));
      this.end();
      Object.assign(this, kept);
      throw this.transient(e) ? { why: this.busy(e) } : e;
    } finally {
      this.holding = false;
      this.changed();
    }
  }

  takeSleep() {
    const n = this.app.state || {};
    if (!n.sleepEnd && !n.sleepLeftS)
      return;
    this.setSleep(n.sleepEnd ? 'track' : Math.ceil(n.sleepLeftS / 60));
    this.app.request('DRAFT', { kind: 'sleep', minutes: 0 }).catch((e) => this.app.fail('bedtime timer', e));
  }

  queueBody(r, ms, paused, id) {
    if (r.tome && (ms === null || this.queue.every((x) => x.tome === r.tome)))
      return Object.assign({ view: 'albumTracks', parent: r.tome },
        ms === null ? {} : { start: r.lib, fromStart: true, startMs: ms },
        paused ? { paused: true } : {}, id ? { fromPlay: id } : {}, revs(this.app, 'albumTracks'));
    const plain = this.queue.slice().sort((a, b) => a.n - b.n);
    const c = plain.indexOf(r);
    let lo = windowFrom(Math.max(0, c - (MAX >> 1)), plain.length);
    let hi = Math.min(plain.length, lo + MAX);
    for (;;) {
      const list = plain.slice(lo, hi);
      const at = new Map(list.map((x, k) => [x, k]));
      const body = Object.assign({ track: list.map((x) => x.first), start: c - lo, startMs: ms, dropMissing: true },
        originsOf(list));
      if (this.shuffle) {
        body.shuffle = true;
        body.order = this.queue.filter((x) => at.has(x)).map((x) => at.get(x));
      }
      if (paused)
        body.paused = true;
      if (id)
        body.fromPlay = id;
      const n = L.encode('PLAY', body).length + L.C.headerBytes;
      const names = body.origins ? body.origins.length : 1;
      if (hi - lo <= 1 || (names <= L.C.playOriginsMax && n <= INNER_MAX))
        return body;
      const extra = Math.max(0, names - L.C.playOriginsMax);
      const drop = Math.max(Math.ceil(Math.max(0, n - INNER_MAX) / ROW_MAX), Math.ceil((hi - lo) * extra / names));
      for (let k = 0; k < drop && hi - lo > 1; k++) {
        if (hi - 1 - c > c - lo)
          hi--;
        else
          lo++;
      }
    }
  }

  async give(r, ms, playing) {
    const id = this.play ? this.play.id : 0;
    const s = this.app.state || {};
    try {
      let done = false;
      if (this.taken && !r.book && r.slot !== undefined && s.queueRev === this.taken.rev) {
        try {
          await this.app.request('QUEUE_OP', { cmd: 'playAt', rev: this.taken.rev, slot: r.slot, startMs: ms,
            paused: !playing || undefined, fromPlay: id || undefined });
          done = true;
        } catch (e) {
          if (e.code !== L.E.staleRev)
            throw e;
        }
      }
      if (!done)
        await this.app.request('PLAY', this.queueBody(r, ms, !playing, id));
    } catch (e) {
      const late = e.code === 0 || (e.code === L.E.busy && e.why === 'busy');
      if (!late || !this.app.main)
        throw e;
      const near = (n) => ms === null || Math.abs((n.positionMs || 0) - ms) <= L.C.pushGateMs;
      const landed = (n) => n.queueRev !== s.queueRev ||
        (n.track === r.first && (playing ? !!n.playing : !n.playing && near(n)));
      const n = landed(this.app.state || {}) ? this.app.state : await this.next();
      if (!n || !landed(n))
        throw e;
    }
    const n = this.app.state || {};
    if (!r.tome && !this.queue.every((x) => x.book) && (n.repeat || 'off') !== this.repeat)
      this.app.request('TRANSPORT', { cmd: 'repeat', repeat: this.repeat }).catch((e) => this.app.fail('repeat', e));
    if (this.sleep === 'track')
      this.app.request('DRAFT', { kind: 'sleep', sleepEnd: true }).catch((e) => this.app.fail('bedtime timer', e));
    else if (this.sleepAt) {
      const minutes = Math.max(1, Math.ceil((this.sleepAt - Date.now()) / 60000));
      this.app.request('DRAFT', { kind: 'sleep', minutes }).catch((e) => this.app.fail('bedtime timer', e));
    }
    this.setSleep(null);
    this.dropLoad();
    this.era++;
    this.stop();
    this.queue = [];
    this.at = -1;
    this.taken = null;
  }

  async hand(r, ms, playing, resume) {
    this.holding = true;
    let back = null;
    try {
      await this.give(r, ms, playing);
    } catch (e) {
      back = e;
    } finally {
      this.holding = false;
    }
    if (back) {
      if (back.why === 'a newer play')
        this.end();
      else if (resume)
        resume();
      this.changed();
      throw back;
    }
    this.changed();
  }

  toDevice() {
    if (this.waitThru) {
      this.dropThru();
      this.changed();
      return Promise.resolve();
    }
    this.unfade();
    this.shape();
    let r = null;
    let ms = 0;
    const playing = !!this.play && !this.audio.paused;
    if (this.play) {
      r = this.row();
      this.audio.pause();
      ms = this.position();
      const seek = !!this.seekT;
      clearTimeout(this.seekT);
      this.seekT = 0;
      this.app.push('WEB_PLAYED', { playId: this.play.id, positionMs: ms, playing: false, seek });
    } else if (this.asking) {
      r = this.asking;
      ms = this.askHow.at || (this.kept && this.kept.row === r ? this.kept.ms : this.askHow.handoff && r.tome ? null : 0);
    } else if (this.skipT) {
      const j = this.step(this.at, 1);
      r = j < 0 ? null : this.queue[j];
    }
    if (!r)
      return Promise.resolve();
    const later = !this.play;
    this.unskip();
    this.asking = null;
    this.dropPre();
    return this.hand(r, ms, playing || later, () => {
      if (playing && this.play)
        this.audio.play().catch((e) => this.refused(e));
      else if (later && ms === null)
        this.resume();
      else if (later)
        this.go(Math.max(0, this.queue.indexOf(r)), { at: ms });
    });
  }

  sendQueue(i) {
    const r = this.queue[i];
    if (!r)
      return Promise.resolve();
    this.stop();
    return this.hand(r, 0, true, null);
  }

  view() {
    const r = this.row();
    if (!r)
      return { playing: false, browser: true, volumePct: Math.round(this.vol * 100), maxVolumePct: 100,
        shuffle: this.shuffle, repeat: this.repeat };
    return {
      track: r.first, title: r.name, artist: r.artist || '', album: r.album || '', durationMs: this.duration(),
      positionMs: this.position(), playing: !!this.play && !this.audio.paused, browser: true, book: !!r.book || undefined,
      volumePct: Math.round(this.vol * 100), maxVolumePct: 100, shuffle: this.shuffle && !r.tome,
      repeat: r.tome ? 'off' : this.repeat,
    };
  }
}
