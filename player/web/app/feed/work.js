import { open as openAac } from './aac.js';
import { Alac, packetMax } from './alac.js';
import { open as openFlac } from './flac.js';
import { init, quiet, segment, wrap } from './fmp4.js';
import { open as openMp3 } from './mp3.js';
import { open as openMp4 } from './mp4.js';
import { Pcm, open as openPcm } from './pcm.js';

const HEAD = 65536;
const RANGE = 1 << 20;
const GAP = 65536;
const DRY_MAX = 32 << 20;
const FIRST_S = 0.2;
const THIN_S = 0.1;
const NEXT_S = 0.5;
const EDGE_S = 0.02;
const COPIED = { flac: openFlac, mp3: openMp3, aac: openAac };

let job = null;

class Held {
  constructor(room) {
    this.b = new Uint8Array(room);
    this.reset(0);
  }

  reset(off) {
    this.off = off;
    this.n = 0;
  }

  end() {
    return this.off + this.n;
  }

  has(off, size) {
    return off >= this.off && off + size <= this.end();
  }

  get(off, size) {
    return this.b.subarray(off - this.off, off - this.off + size);
  }

  push(b, keep) {
    if (this.n + b.length > this.b.length) {
      const gone = Math.max(0, Math.min(keep - this.off, this.n));
      this.b.copyWithin(0, gone, this.n);
      this.off += gone;
      this.n -= gone;
    }
    this.b.set(b, this.n);
    this.n += b.length;
  }
}

class Job {
  constructor({ n, kind, from, until, dur, exact, raw }) {
    Object.assign(this, { n, kind, from, until, dur, exact, raw });
    this.size = 0;
    this.seq = 0;
    this.dry = 0;
    this.want = null;
    this.asked = false;
    this.more = false;
    this.count = 0;
    this.goal = 0;
    this.why = '';
  }

  post(m, move) {
    postMessage(Object.assign({ n: this.n }, m), move || []);
  }

  need(off, count) {
    this.dry += count;
    if (this.dry > DRY_MAX)
      throw new Error('too much read with no audio in it');
    this.asked = true;
    this.post({ need: { off, count } });
  }

  read(off, count) {
    return new Promise((done) => {
      this.want = { b: new Uint8Array(count), got: 0, done };
      this.need(off, count);
    });
  }

  bytes({ b, size, end }) {
    this.size = size;
    this.asked = !end;
    const w = this.want;
    if (!w) {
      this.keep(b);
      this.run();
      return;
    }
    w.b.set(b, w.got);
    w.got += b.length;
    if (end) {
      this.want = null;
      w.done(w.b.subarray(0, w.got));
    }
  }

  async start() {
    try {
      const head = await this.read(0, HEAD);
      const first = (off, n) => off === 0 && n <= head.length ? head.subarray(0, n) : this.read(off, n);
      const c = await this.open(first);
      if (!c) {
        this.post({ plain: true });
        return;
      }
      this.rate = c.rate;
      if (!this.length)
        throw new Error('no audio');
      this.cut = this.exact ? Math.round(this.from * c.rate) : 0;
      this.begin(this.from, head);
      const b = this.raw ? null : init(Object.assign({ kind: this.kind, length: this.length }, c)).buffer;
      const each = this.f ? this.size * c.rate / this.length : c.rate * c.channels * Math.ceil(c.depth / 8);
      const { rate, channels } = c;
      this.post({ ready: { init: b, rate, channels, length: this.length / rate, first: this.cut / rate, each,
        lead: (c.lead || 0) / c.rate, trim: !!c.trim, loose: !!c.loose, rough: !!c.rough,
        clock: c.clock || rate,
        key: c.info ? this.size + ' ' + c.info.join() : '' } }, b ? [b] : []);
    } catch (e) {
      this.post({ last: true, why: e.message });
    }
  }

  seek({ n, seek }) {
    this.n = n;
    this.want = null;
    this.dry = 0;
    this.why = '';
    this.count = 0;
    this.asked = false;
    this.more = false;
    this.goal = Math.ceil(this.rate * FIRST_S);
    this.begin(seek, null);
  }

  stopAt() {
    return this.until ? Math.min(this.length, Math.round(this.until * this.rate)) : this.length;
  }

  ask({ thin, on }) {
    this.more = true;
    this.on = this.on || on;
    this.goal = this.goal || Math.ceil(this.rate * (thin ? THIN_S : NEXT_S));
    this.run();
  }

  send(last, end, b) {
    const m = { last, why: last ? this.why : '' };
    if (last)
      m.end = end / this.rate;
    this.more = false;
    this.goal = 0;
    if (b) {
      m.seg = b.buffer;
      m.from = this.sent / this.rate;
      m.to = (this.sent + this.count) / this.rate;
      this.count = 0;
      this.dry = 0;
    }
    this.post(m, b ? [b.buffer] : []);
  }
}

class Packets extends Job {
  async open(first) {
    const t = this.kind === 'pcm' ? await openPcm(first, this.size) : await openMp4(first, this.size);
    if (!t)
      return null;
    const c = t.config;
    this.scale = c.rate / t.scale;
    this.lead = Math.round(t.start * this.scale);
    this.length = Math.round(t.length * this.scale);
    this.track = t;
    this.codec = this.kind === 'pcm' ? new Pcm(t) : new Alac(c);
    this.pcm = Array.from({ length: c.channels }, () => new Int32Array(Math.ceil(c.rate * NEXT_S) + c.frameMax));
    this.held = new Held(HEAD + RANGE + GAP + packetMax(c));
    return { rate: c.rate, channels: c.channels, depth: c.depth };
  }

  begin(time, head) {
    const t = this.track;
    const p = t.packetAt((Math.max(0, Math.floor(time * this.rate)) + this.lead) / this.scale);
    this.at = Math.round(p.time * this.scale);
    this.inside = time * this.rate < this.length;
    this.stop = this.stopAt() + this.lead;
    this.tail = this.end(Math.max(t.packetAt((this.stop - 1) / this.scale).i, p.i));
    this.list = t.from(p.i);
    this.next = null;
    this.step();
    this.sent = this.at;
    this.goal = Math.ceil(this.rate * FIRST_S);
    if (head && this.next && this.next.off < head.length) {
      this.held.reset(this.next.off);
      this.held.push(head.subarray(this.next.off), this.next.off);
    }
  }

  keep(b) {
    if (this.next)
      this.held.push(b, this.next.off);
  }

  end(i) {
    try {
      const z = this.track.from(i).next().value;
      return z.off + z.size;
    } catch {
      return this.size;
    }
  }

  step() {
    try {
      this.next = this.list.next().value || null;
    } catch (e) {
      this.next = null;
      this.why = e.message;
    }
  }

  run() {
    while (this.more) {
      const p = this.next;
      if (!p || this.at >= this.stop) {
        this.flush(true);
        return;
      }
      try {
        if (!this.held.has(p.off, p.size)) {
          this.fetch(p);
          return;
        }
        this.take(this.codec.decode(this.held.get(p.off, p.size)));
      } catch (e) {
        this.why = `packet ${p.i}: ${e.message}`;
        this.flush(true);
        return;
      }
      this.step();
      if (this.count >= this.goal)
        this.flush(false);
    }
  }

  fetch(p) {
    if (this.asked)
      return;
    if (p.off < this.held.off || p.off > this.held.end() + GAP)
      this.held.reset(p.off);
    const from = this.held.end();
    this.need(from, Math.min(RANGE, Math.max(this.tail, p.off + p.size) - from));
  }

  take(n) {
    const lo = Math.max(this.lead + this.cut - this.at, 0);
    const hi = Math.min(this.stop - this.at, n);
    if (hi > lo) {
      if (!this.count)
        this.sent = this.at + lo - this.lead;
      this.pcm.forEach((x, ch) => x.set(this.codec.out[ch].subarray(lo, hi), this.count));
      this.count += hi - lo;
    }
    this.at += n;
  }

  flush(last) {
    if (last && !this.why && !this.seq && !this.count && this.inside)
      this.why = 'no audio';
    const { depth } = this.track.config;
    const { sent: time, pcm: chans, count } = this;
    const b = count ? segment({ seq: ++this.seq, time, chans, count, depth }) : null;
    this.send(last, Math.max(0, Math.min(this.at, this.stop) - this.lead), b);
  }
}

class Copy extends Job {
  async open(first) {
    const f = await COPIED[this.kind](first, this.size, this);
    if (!f)
      return null;
    this.f = f;
    this.length = f.length || f.guess;
    if (!this.length)
      return null;
    this.frames = f.frames;
    this.most = f.most;
    this.lead = f.lead;
    this.held = new Held(HEAD + RANGE + GAP + 4 * this.most);
    this.parts = [];
    return f;
  }

  begin(time, head) {
    const sure = this.until || this.f.length && !(this.f.rough && time > EDGE_S);
    this.stop = sure ? this.stopAt() + this.lead : Infinity;
    this.least = Math.max(0, Math.min(Math.floor(time * this.rate), this.length - 1)) + this.lead;
    this.parts = [];
    this.goal = Math.ceil(this.rate * FIRST_S);
    this.placed = false;
    this.on = false;
    this.find(this.n, head);
  }

  async find(n, head) {
    try {
      const from = this.least > this.lead ? Math.max(this.least - this.f.pre, 0) : 0;
      const { at, off } = await this.f.place(from, (o, c) => this.read(o, c));
      if (this.n !== n)
        return;
      this.held.reset(off);
      if (head && off < head.length)
        this.held.push(head.subarray(off), off);
      this.off = off;
      this.at = at;
      this.frames.reset(at, off);
      this.placed = true;
      this.run();
    } catch (e) {
      if (this.n !== n)
        return;
      this.why = e.message;
      this.send(true, this.least - this.lead);
    }
  }

  keep(b) {
    if (this.placed)
      this.held.push(b, this.off);
  }

  run() {
    while (this.more && this.placed) {
      if (this.at >= this.stop) {
        this.flush(true);
        return;
      }
      const eof = this.held.end() >= this.size;
      const b = this.held.get(this.off, this.held.end() - this.off);
      let r = null;
      try {
        r = this.frames.next(b, eof, b.length >= 3 * this.most);
      } catch (e) {
        this.why = e.message;
        this.flush(true);
        return;
      }
      if (r) {
        this.take(b, r);
        if (this.count >= this.goal)
          this.flush(false);
        continue;
      }
      if (eof) {
        this.flush(true);
        return;
      }
      if (b.length > 4 * this.most) {
        this.off += b.length - this.most;
        this.frames.begin(this.off);
      }
      if (!this.asked)
        try {
          this.need(this.held.end(), Math.min(RANGE, this.size - this.held.end()));
        } catch (e) {
          this.why = e.message;
          this.flush(true);
        }
      return;
    }
  }

  take(b, r) {
    this.off += r.skip + r.size;
    const hole = Math.max(this.at, this.on ? this.cut + this.lead : this.least);
    if (Math.min(r.at, this.stop) > hole)
      this.add({ at: hole, n: Math.min(r.at, this.stop) - hole, b: null });
    this.at = r.at + r.n;
    if (r.at < this.stop && (this.on ? r.at >= this.cut + this.lead : this.at > this.least - this.f.pre))
      this.add({ at: r.at, n: r.n, b: b.slice(r.skip, r.skip + r.size) });
  }

  add(p) {
    if (!this.count)
      this.sent = p.at - this.lead;
    this.parts.push(p);
    this.count += p.n;
  }

  flush(last) {
    if (last && !this.why && !this.seq && !this.count && !this.on && this.least < this.stop)
      this.why = 'no audio';
    this.send(last, Math.min(this.at, this.stop) - this.lead, this.count ? this.pack() : null);
    this.parts = [];
  }

  pack() {
    const { channels, depth } = this.f;
    const seq = ++this.seq;
    const list = this.parts.flatMap((p) => p.b ? [p] : quiet({ at: p.at, n: p.n, channels, depth }));
    const data = new Uint8Array(list.reduce((n, p) => n + p.b.length, 0));
    let at = 0;
    for (const p of list) {
      data.set(p.b, at);
      at += p.b.length;
    }
    if (this.raw)
      return data;
    const [cuts, sizes] = [list.map((p) => p.n), list.map((p) => p.b.length)];
    return wrap({ seq, time: this.sent + this.lead, cuts, sizes, data });
  }
}

function hear(m) {
  if (m.open) {
    job = new (COPIED[m.kind] ? Copy : Packets)(m);
    job.start();
  } else if (m.stop) {
    job = null;
  } else if (job && m.seek !== undefined) {
    job.seek(m);
  } else if (job && m.n === job.n) {
    if (m.b)
      job.bytes(m);
    else if (m.more)
      job.ask(m);
  }
}

onmessage = (e) => {
  hear(e.data);
  setTimeout(() => postMessage({ ok: true }));
};
