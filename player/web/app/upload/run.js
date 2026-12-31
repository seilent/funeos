import * as L from '../link.js';
import { Sha256 } from '../crypto/sha256.js';
import * as card from '../card.js';
import * as Q from './queue.js';
import { ROOTS, bothName, pathWhy, split, join, internal, rel } from './names.js';
import { PLAYS } from '../player.js';

const CHUNK = L.C.fileChunk;
const MARK = L.C.fileMarkBytes;
const WINDOW = L.C.fileWindowBytes;
const READ = 1048576;
const RATE_MS = 5000;
const TICK_MS = 250;

export const PLAYING = 'waiting: ' + PLAYS;
export const MISMATCH = 'the card copy does not match this file';
export const UNVERIFIED = 'the device could not verify this file';
export const LINK = 'disconnected from the device';
export const UNREAD = 'the file cannot be read: choose it again';
export const ODD = 'the device sent a wrong reply';
const DATA_FULL = 'the device has no room for its library files';
const BUSY = Object.assign({}, card.BUSY, {
  idle: 'upload stopped', 'upload running': 'another upload is running', playing: PLAYING, preparing: 'preparing',
  mtp: 'waiting: ' + card.BUSY.mtp,
});
const WAITS = new Set(['upload running', 'preparing', 'mtp']);
const LIVE = new Set(['queued', 'paused', 'active']);

function place(target) {
  return internal(target) ? [ROOTS[1], ...rel(target).split('/')].filter(Boolean).join(' > ') : target || ROOTS[0];
}

class Hasher {
  constructor(file, live, pos, h) {
    this.file = file;
    this.live = live;
    this.pos = pos || 0;
    this.h = h ? h.copy() : new Sha256();
    this.chain = Promise.resolve();
  }

  to(end) {
    this.chain = this.chain.then(async () => {
      while (this.pos < end && this.live()) {
        const n = Math.min(READ, end - this.pos);
        this.h.update(new Uint8Array(await this.file.slice(this.pos, this.pos + n).arrayBuffer()));
        this.pos += n;
      }
    });
    return this.chain;
  }

  async reset(pos, h) {
    await this.chain.catch(() => {});
    this.chain = Promise.resolve();
    this.pos = pos;
    this.h = h.copy();
  }
}

export class Uploads {
  constructor(app) {
    this.app = app;
    this.batch = null;
    this.ears = new Set();
    this.acks = new Map();
    this.samples = [];
    this.running = false;
    this.again = false;
    this.pending = null;
    this.movedAt = 0;
    this.movedT = 0;
    app.on('CARD_ACK', (b) => this.ack(b));
    app.on('STATE', (s) => this.state(s));
    app.on('authed', () => this.authed());
    app.on('lost', () => this.lost());
    addEventListener('storage', (e) => this.stored(e.key, e.newValue));
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  area() {
    return !!this.batch && internal(this.batch.target);
  }

  changed() {
    clearTimeout(this.movedT);
    this.movedT = 0;
    this.movedAt = Date.now();
    for (const fn of this.ears)
      fn(this.batch);
  }

  moved() {
    const wait = TICK_MS - (Date.now() - this.movedAt);
    if (wait <= 0)
      this.changed();
    else if (!this.movedT)
      this.movedT = setTimeout(() => this.changed(), wait);
  }

  save() {
    const b = this.batch;
    if (!b || !this.app.hello)
      return;
    b.kept = Q.save(this.app.hello.webId, b);
  }

  authed() {
    const b = this.batch;
    if (!b) {
      this.restore();
      return;
    }
    this.merge();
    if (b.state === 'paused' && b.why === LINK && b.files.every((f) => !LIVE.has(f.state) || f.file))
      this.resume();
  }

  restore() {
    if (this.batch || !this.app.hello)
      return;
    const q = Q.load(this.app.hello.webId);
    if (!q || !q.files.some((f) => LIVE.has(f.state)))
      return;
    this.batch = {
      target: q.target, mkdir: q.mkdir, made: q.made, skipped: q.skipped, kept: true, worked: false, card: q.card,
      vfat: !!q.vfat, state: 'stopped', why: 'drop or choose the folder again in ' + place(q.target) + ' to go on',
      gen: 0, gone: q.gone,
      files: q.files.map((f) => Object.assign({}, f, {
        got: f.good || 0, state: LIVE.has(f.state) ? 'queued' : f.state,
      })),
    };
    this.changed();
  }

  merge() {
    const b = this.batch;
    if (!b || b.state === 'running' || !this.app.hello)
      return;
    const q = Q.load(this.app.hello.webId);
    if (!q)
      return;
    const by = new Map(q.files.map((f) => [f.to + '\n' + f.size + '\n' + f.mtime, f]));
    for (const f of b.files) {
      const s = by.get(f.to + '\n' + f.size + '\n' + f.mtime);
      if (s && LIVE.has(f.state) && !LIVE.has(s.state)) {
        f.state = s.state;
        f.id = undefined;
      }
    }
    this.changed();
  }

  stored(key, value) {
    if (!this.app.hello || key !== Q.key(this.app.hello.webId) || !this.batch || this.batch.state === 'running')
      return;
    if (value === null) {
      if (!this.busy())
        this.batch = null;
      this.changed();
      return;
    }
    this.merge();
  }

  rematch(dropped, target) {
    const b = this.batch;
    if (!b || b.state !== 'stopped' || b.target !== target)
      return false;
    const m = Q.rematch(b, dropped);
    if (!m.matched)
      return false;
    for (const f of b.files)
      if (f.state === 'queued' && !f.file) {
        f.state = 'failed';
        f.why = 'not in the new drop';
      }
    b.state = 'running';
    b.why = '';
    b.gen++;
    this.save();
    this.run();
    return true;
  }

  start(target, planned) {
    if (this.busy())
      return false;
    if (this.batch && this.app.hello)
      Q.drop(this.app.hello.webId);
    this.batch = {
      target, mkdir: planned.mkdir.slice(), made: [], skipped: planned.skipped.slice(), kept: true, worked: false,
      card: planned.card || null, vfat: !!planned.vfat, state: 'running', why: '', gen: 0,
      files: planned.files.map((f) => Object.assign({ state: 'queued', got: 0 }, f)),
    };
    this.samples = [];
    this.save();
    this.changed();
    this.run();
    return true;
  }

  busy() {
    const b = this.batch;
    return !!b && b.state !== 'done' && b.state !== 'cancelled' && b.state !== 'stopped';
  }

  clear() {
    if (this.busy())
      return;
    this.batch = null;
    if (this.app.hello)
      Q.drop(this.app.hello.webId);
    this.changed();
  }

  totals() {
    const b = this.batch;
    const t = { files: 0, bytes: 0, done: 0, got: 0, failed: 0, cancelled: 0, skipped: b ? b.skipped.length : 0 };
    if (!b)
      return t;
    if (b.gone) {
      t.files += b.gone.files;
      t.done += b.gone.files;
      t.bytes += b.gone.bytes;
      t.got += b.gone.bytes;
    }
    for (const f of b.files) {
      if (f.state === 'cancelled' || f.state === 'failed') {
        t[f.state]++;
        continue;
      }
      t.files++;
      t.bytes += f.size;
      t.got += f.state === 'done' ? f.size : f.got || 0;
      if (f.state === 'done')
        t.done++;
    }
    return t;
  }

  sum(t) {
    let s = t.done + ' of ' + t.files + ' files, ' + card.size(t.got) + ' of ' + card.size(t.bytes);
    if (t.failed)
      s += ', ' + t.failed + ' failed';
    if (t.cancelled && this.batch && this.batch.state !== 'cancelled')
      s += ', ' + t.cancelled + ' cancelled';
    return s;
  }

  sample(n) {
    const now = Date.now();
    this.samples.push({ at: now, n });
    while (this.samples.length && now - this.samples[0].at >= RATE_MS)
      this.samples.shift();
  }

  rate() {
    const now = Date.now();
    this.samples = this.samples.filter((s) => now - s.at < RATE_MS);
    if (this.samples.length < 2)
      return 0;
    const n = this.samples.reduce((a, s) => a + s.n, 0);
    return (n * 1000) / Math.max(1, now - this.samples[0].at);
  }

  async run() {
    if (this.running) {
      this.again = true;
      return;
    }
    this.running = true;
    try {
      do {
        this.again = false;
        if (this.batch)
          await this.pump(this.batch);
      } while (this.again);
    } finally {
      this.running = false;
    }
  }

  async pump(b) {
    const go = () => b === this.batch && b.state === 'running';
    while (go() && b.mkdir.length) {
      const d = b.mkdir[0];
      const g = b.gen;
      let made = true;
      try {
        await card.op(this.app, 'mkdir', { path: [d] });
      } catch (e) {
        if (b.gen !== g)
          continue;
        if (e.code !== L.E.exists) {
          this.refused(b, null, e);
          return;
        }
        made = false;
      }
      if (made)
        b.made.push(d);
      if (b.gen !== g)
        continue;
      b.worked = true;
      b.mkdir.shift();
      this.save();
      this.changed();
    }
    while (go()) {
      if (b.pausing) {
        b.pausing = false;
        b.state = 'paused';
        this.save();
        this.changed();
        return;
      }
      if (this.pending) {
        await this.pending;
        continue;
      }
      const f = b.files.find((x) => x.state === 'queued');
      if (!f) {
        b.state = 'done';
        b.endAt = Date.now();
        this.save();
        this.changed();
        return;
      }
      await this.file(b, f);
    }
  }

  until(f, ok) {
    if (ok())
      return Promise.resolve(true);
    return new Promise((resolve) => this.acks.set(f.id, { ok, resolve }));
  }

  async file(b, f) {
    f.state = 'active';
    f.why = '';
    this.changed();
    const g = b.gen;
    const on = () => b.gen === g && f.state === 'active';
    if (f.good && !f.goodHash && !f.restartNext) {
      const pre = new Hasher(f.file, on);
      try {
        await pre.to(f.good);
      } catch (e) {
        this.fail(f, UNREAD);
        return;
      }
      if (!on())
        return;
      f.goodHash = pre.h.copy();
    }
    const body = { path: f.to, size: f.size, mtime: Math.floor(f.mtime / 1000) };
    if (f.replace)
      body.replace = true;
    if (f.restartNext)
      body.restart = true;
    let r;
    try {
      r = await this.app.request('CARD_PUT', body);
    } catch (e) {
      if (b.gen === g && f.state === 'active')
        await this.refused(b, f, e);
      return;
    }
    if (!on()) {
      if (f.state === 'cancelled') {
        this.drop([r.id], internal(f.to));
        return;
      }
      f.part = true;
      f.pid = r.id;
      this.save();
      this.close(r.id);
      return;
    }
    b.worked = true;
    f.part = true;
    if (f.restartNext) {
      f.restartNext = false;
      f.restarted = true;
    }
    f.id = r.id;
    f.pid = r.id;
    f.durable = 0;
    f.miss = -1;
    const id = f.id;
    const live = () => on() && f.id === id;
    let at = Number(r.offset || 0);
    if (!Number.isSafeInteger(at) || at < 0 || at > f.size || at % MARK !== 0) {
      await this.failOpen(f, ODD);
      return;
    }
    let hs;
    if (at === f.good && f.goodHash) {
      hs = new Hasher(f.file, live, at, f.goodHash);
    } else {
      hs = at > f.good && f.goodHash ? new Hasher(f.file, live, f.good, f.goodHash) : new Hasher(f.file, live);
      f.goodHash = null;
      hs.to(at).then(() => {
        if (live() && hs.pos === at)
          f.goodHash = hs.h.copy();
      }, () => {});
    }
    f.good = at;
    f.got = at;
    f.wrote = at;
    for (;;) {
      const end = Math.min(f.size, f.good + MARK);
      while (at < end) {
        if (!live())
          return;
        const n = Math.min(CHUNK, end - at);
        if (!await this.until(f, () => at + n - f.wrote <= WINDOW) || !live())
          return;
        let data;
        try {
          data = new Uint8Array(await f.file.slice(at, at + n).arrayBuffer());
        } catch (e) {
          await this.failOpen(f, UNREAD);
          return;
        }
        if (!live())
          return;
        if (!this.app.push('CARD_DATA', { id: f.id, offset: at, data }, true)) {
          this.halt(b, f, LINK);
          return;
        }
        at += n;
        f.got = at;
        this.sample(n);
        this.moved();
      }
      if (!live())
        return;
      try {
        await hs.to(at);
      } catch (e) {
        await this.failOpen(f, UNREAD);
        return;
      }
      if (!live())
        return;
      if (at > f.good && at % MARK === 0) {
        if (!await this.until(f, () => f.durable >= at) || !live())
          return;
        let m;
        try {
          m = await this.app.request('CARD_MARK', { id: f.id, offset: at, sha256: hs.h.digest() });
        } catch (e) {
          if (live() && e.code === L.E.badValue)
            await this.failOpen(f, UNVERIFIED);
          else if (live())
            await this.refused(b, f, e);
          return;
        }
        if (!live())
          return;
        if (Number(m.good) === at) {
          f.good = at;
          f.goodHash = hs.h.copy();
          this.save();
        } else if (f.miss === f.good) {
          await this.failOpen(f, UNVERIFIED);
          return;
        } else {
          f.miss = f.good;
          f.durable = f.good;
          f.wrote = f.good;
          await hs.reset(f.good, f.goodHash);
          at = f.good;
          f.got = at;
          this.changed();
          continue;
        }
        if (b.pausing && at < f.size) {
          await this.pauseClose(b, f);
          return;
        }
      }
      if (at >= f.size) {
        const sha256 = hs.h.digest();
        for (let told = false; !told;) {
          f.ended = true;
          f.quiet = false;
          this.changed();
          try {
            await this.app.request('CARD_END', { id: f.id, sha256 });
            told = true;
          } catch (e) {
            if (!live())
              return;
            if (e.code !== L.E.busy || e.why !== 'mtp') {
              await this.refused(b, f, e);
              return;
            }
            f.ended = false;
            f.held = true;
            b.why = BUSY.mtp;
            this.changed();
            await this.until(f, () => f.quiet || b.pausing);
            f.held = false;
            if (b.why === BUSY.mtp)
              b.why = '';
            if (!live())
              return;
            if (b.pausing) {
              await this.pauseClose(b, f);
              return;
            }
          }
          if (!live())
            return;
        }
        f.state = 'done';
        f.id = undefined;
        f.pid = undefined;
        this.save();
        this.changed();
        return;
      }
    }
  }

  hold(p) {
    const mine = p.then(() => {
      if (this.pending === mine)
        this.pending = null;
    });
    this.pending = mine;
    return p;
  }

  close(id) {
    if (!id)
      return Promise.resolve();
    return this.hold(card.op(this.app, 'close', { upload: [id] })
      .catch((e) => this.app.fail('upload', { why: card.why(e, this.area()) })));
  }

  drop(ids, area) {
    return this.hold(card.op(this.app, 'cancel', Object.assign({ upload: ids }, card.own(area)))
      .catch((e) => this.app.fail('cancel', { why: card.why(e, area) })));
  }

  async failOpen(f, why) {
    const id = f.id;
    this.wake(f);
    f.id = undefined;
    this.fail(f, why);
    await this.close(id);
  }

  async pauseClose(b, f) {
    const id = f.id;
    f.id = undefined;
    f.state = 'queued';
    b.pausing = false;
    b.state = 'paused';
    b.why = '';
    b.gen++;
    this.save();
    this.changed();
    await this.close(id);
  }

  pause() {
    const b = this.batch;
    if (!b || !this.busy())
      return;
    const f = b.files.find((x) => x.state === 'active');
    if (f && b.state === 'running') {
      b.pausing = true;
      this.changed();
      if (f.held)
        this.wake(f);
      return;
    }
    b.state = 'paused';
    b.gen++;
    this.save();
    this.changed();
  }

  resume() {
    const b = this.batch;
    if (!b || (b.state !== 'paused' && b.state !== 'waiting'))
      return;
    b.state = 'running';
    b.why = '';
    b.pausing = false;
    b.gen++;
    this.changed();
    this.run();
  }

  retry(f) {
    const b = this.batch;
    if (!b || f.state !== 'failed' || !f.file || !['done', 'running', 'paused', 'waiting'].includes(b.state))
      return;
    if (f.why === UNVERIFIED || f.why === card.word(MISMATCH, this.area()))
      f.restartNext = true;
    f.state = 'queued';
    f.why = '';
    f.ended = false;
    if (b.state === 'done')
      b.state = 'running';
    this.save();
    this.changed();
    if (b.state === 'running')
      this.run();
  }

  async cancel(f) {
    const b = this.batch;
    if (!b)
      return;
    const list = (f ? [f] : b.files).filter((x) => x.state !== 'done' && (f || x.state !== 'cancelled'));
    const ending = list.filter((x) => x.state === 'active' && x.ended);
    const ids = list.filter((x) => x.pid).map((x) => x.pid);
    b.left = (b.left || 0) + list.filter((x) => x.part && !x.pid).length;
    for (const x of list) {
      this.wake(x);
      x.state = 'cancelled';
      x.id = undefined;
      x.pid = undefined;
      x.part = false;
    }
    const body = {};
    if (!f) {
      b.state = 'cancelled';
      b.endAt = Date.now();
      b.gen++;
      if (b.made.length)
        body.path = b.made.slice().reverse();
      if (this.app.hello)
        Q.drop(this.app.hello.webId);
    } else {
      this.save();
    }
    this.changed();
    if (ids.length || body.path) {
      const area = internal(b.target);
      const r = await this.hold(card.ops(this.app, 'cancel', card.own(area), 'path', body.path || [], undefined,
        { upload: ids }).catch((e) => this.app.fail('cancel', { why: card.why(e, area) })));
      const kept = r ? (r.failedWhy || []).filter((w) => w === 'notMade' || w === 'busy').length : 0;
      if (kept)
        b.dirsLeft = (b.dirsLeft || 0) + kept;
    }
    for (const x of ending)
      if (await this.landed(x))
        x.state = 'done';
    if (!f)
      b.endAt = Date.now();
    this.changed();
    if (f && b.state === 'running')
      this.run();
  }

  wake(f) {
    const w = this.acks.get(f.id);
    if (w) {
      this.acks.delete(f.id);
      w.resolve(false);
    }
  }

  ack(a) {
    const b = this.batch;
    if (a.id === 0) {
      if (b && b.state === 'waiting' && WAITS.has(b.word)) {
        if (a.text === 'playing' || (this.app.state || {}).playing) {
          b.why = PLAYING;
          b.word = 'playing';
          this.changed();
        } else {
          this.resume();
        }
      }
      return;
    }
    if (!b || !Number.isInteger(a.id) || a.id <= 0)
      return;
    const f = b.files.find((x) => x.id === a.id);
    if (!f)
      return;
    if (a.code === undefined) {
      f.durable = Math.max(f.durable || 0, Number(a.durable || 0));
      f.wrote = Math.max(f.wrote || 0, Number(a.wrote || 0));
      f.quiet = f.quiet || a.text === 'quiet';
      const w = this.acks.get(a.id);
      if (w && w.ok()) {
        this.acks.delete(a.id);
        w.resolve(true);
      }
      return;
    }
    this.wake(f);
    f.id = undefined;
    const c = a.code;
    const text = a.text || '';
    if (c === 'noSpace')
      this.halt(b, f, text === 'data full' ? DATA_FULL : this.fullWhy());
    else if (c === 'noCard')
      this.halt(b, f, 'no card');
    else if (c === 'busy')
      this.halt(b, f, BUSY[text] || 'card busy', text);
    else if (c === 'writeError')
      this.halt(b, f, text === 'readOnly' ? 'card read only' : 'card error');
    else if (c === 'offsetMismatch')
      this.halt(b, f, 'card error');
    else
      this.fail(f, text);
  }

  left() {
    const t = this.totals();
    return Math.max(0, t.bytes - t.got);
  }

  fullWhy() {
    const area = this.area();
    return card.word('card full', area) + ': ' + card.size(this.left() + (area ? 0 : L.C.fileReserveBytes)) +
      ' needed, empty the trash on the device';
  }

  halt(b, f, why, word) {
    if (f && f.state === 'active') {
      f.state = 'queued';
      f.got = f.good || 0;
    }
    if (f)
      f.id = undefined;
    if (b.state === 'cancelled' || b !== this.batch)
      return;
    b.state = word === 'playing' || WAITS.has(word) ? 'waiting' : 'paused';
    b.why = card.word(why, internal(b.target));
    b.word = word || '';
    b.pausing = false;
    b.gen++;
    this.save();
    this.changed();
  }

  fail(f, why) {
    f.state = 'failed';
    f.why = card.word(why, internal(f.to));
    f.id = undefined;
    this.save();
    this.changed();
  }

  async landed(f) {
    const [dir, name] = split(f.to);
    let got;
    try {
      got = await card.list(this.app, dir);
    } catch (e) {
      return false;
    }
    return got.rows.some((r) => !r.dir && r.name === name && Number(r.size) === f.size);
  }

  async refused(b, f, e) {
    const E = L.E;
    if (f && e.code === E.exists && f.ended) {
      const g = b.gen;
      const got = await this.landed(f);
      if (b.gen !== g || f.state !== 'active')
        return;
      if (got) {
        f.state = 'done';
        f.id = undefined;
        this.save();
        this.changed();
        return;
      }
    }
    if (f && e.code === E.exists && f.keep) {
      f.keep++;
      const [dir] = split(f.to);
      const to = bothName(f.name, f.keep);
      const long = pathWhy(join(dir, to), b.vfat);
      if (long) {
        this.fail(f, long);
        return;
      }
      f.to = join(dir, to);
      f.state = 'queued';
      this.save();
      return;
    }
    if (f && e.code === E.crc && !f.restarted) {
      f.restartNext = true;
      f.ended = false;
      f.state = 'queued';
      f.got = 0;
      f.id = undefined;
      return;
    }
    const own = e.code === undefined ? e.message : e.code === E.notFound ? 'its folder is not on the card' :
      e.code === E.busy && e.why === 'in use' ? 'in use by the player' :
        e.code === E.refused && e.why === 'locked' ? 'a name the device keeps for itself' : '';
    if (f && own) {
      this.fail(f, own);
      return;
    }
    if (e.code === E.busy) {
      this.halt(b, f, BUSY[e.why] || 'card busy', e.why);
      return;
    }
    if (e.code === E.noSpace) {
      this.halt(b, f, e.why === 'data full' ? DATA_FULL : this.fullWhy());
      return;
    }
    if (e.code === E.noCard) {
      this.halt(b, f, 'no card');
      return;
    }
    if (e.code === E.readOnly) {
      this.halt(b, f, 'card read only');
      return;
    }
    if (f && e.code === E.badValue && e.why === 'not verified') {
      await this.failOpen(f, UNVERIFIED);
      return;
    }
    if (f && (e.code === E.exists || e.code === E.badValue || e.code === E.tooBig || e.code === E.crc)) {
      this.fail(f, e.code === E.exists ? 'already there' : e.code === E.crc ? MISMATCH : e.why || 'refused');
      return;
    }
    this.halt(b, f, card.why(e, internal(b.target)));
  }

  state(s) {
    const b = this.batch;
    if (b && b.state === 'waiting' && b.word === 'playing' && !s.playing)
      this.resume();
  }

  lost() {
    const b = this.batch;
    if (!b)
      return;
    for (const f of b.files) {
      this.wake(f);
      if (f.state === 'active') {
        f.state = 'queued';
        f.got = f.good || 0;
      }
      f.id = undefined;
      f.pid = undefined;
    }
    if (b.state === 'running' || b.state === 'waiting') {
      b.state = 'paused';
      b.why = LINK;
      b.gen++;
    }
    this.pending = null;
    this.changed();
  }
}
