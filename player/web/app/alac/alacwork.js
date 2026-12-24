import { Alac, packetMax } from './alac.js';
import { init, segment } from './fmp4.js';
import { open } from './mp4.js';

const HEAD = 65536;
const RANGE = 1 << 20;
const GAP = 65536;
const DRY_MAX = 32 << 20;
const FIRST_S = 0.2;
const THIN_S = 0.1;
const NEXT_S = 0.5;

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
  constructor({ n, from, until }) {
    this.n = n;
    this.from = from;
    this.until = until;
    this.size = 0;
    this.seq = 0;
    this.dry = 0;
    this.want = null;
    this.asked = false;
    this.more = false;
    this.track = null;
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
      if (this.next)
        this.held.push(b, this.next.off);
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
      const t = await open(first, this.size);
      const c = t.config;
      this.scale = c.rate / t.scale;
      this.lead = Math.round(t.start * this.scale);
      this.length = Math.round(t.length * this.scale);
      if (!this.length)
        throw new Error('no audio');
      this.track = t;
      this.alac = new Alac(c);
      this.pcm = Array.from({ length: c.channels }, () => new Int32Array(Math.ceil(c.rate * NEXT_S) + c.frameMax));
      this.held = new Held(HEAD + RANGE + GAP + packetMax(c));
      this.aim(this.from);
      if (this.next && this.next.off < head.length) {
        this.held.reset(this.next.off);
        this.held.push(head.subarray(this.next.off), this.next.off);
      }
      const b = init({ rate: c.rate, channels: c.channels, depth: c.depth, length: this.length });
      const each = c.rate * c.channels * Math.ceil(c.depth / 8);
      this.post({ ready: { init: b.buffer, length: this.length / c.rate, each } }, [b.buffer]);
    } catch (e) {
      this.post({ last: true, why: e.message });
    }
  }

  aim(time) {
    const t = this.track;
    const { rate } = t.config;
    const p = t.packetAt((Math.floor(time * rate) + this.lead) / this.scale);
    this.at = Math.round(p.time * this.scale);
    this.inside = time * rate < this.length;
    this.dry = 0;
    this.stop = this.until ? Math.min(this.length, Math.ceil(this.until * rate)) + this.lead : this.length + this.lead;
    this.tail = this.end(Math.max(t.packetAt((this.stop - 1) / this.scale).i, p.i));
    this.list = t.from(p.i);
    this.next = null;
    this.why = '';
    this.step();
    this.sent = 0;
    this.count = 0;
    this.goal = Math.ceil(rate * FIRST_S);
    this.asked = false;
    this.more = false;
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

  seek({ n, seek }) {
    this.n = n;
    this.aim(seek);
  }

  ask(thin) {
    this.more = true;
    this.goal = this.goal || Math.ceil(this.track.config.rate * (thin ? THIN_S : NEXT_S));
    this.run();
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
        this.take(this.alac.decode(this.held.get(p.off, p.size)));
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
    const lo = Math.max(this.lead - this.at, 0);
    const hi = Math.min(this.lead + this.length - this.at, n);
    if (hi > lo) {
      if (!this.count)
        this.sent = this.at + lo - this.lead;
      this.pcm.forEach((x, ch) => x.set(this.alac.out[ch].subarray(lo, hi), this.count));
      this.count += hi - lo;
    }
    this.at += n;
  }

  flush(last) {
    const { rate, depth } = this.track.config;
    const none = !this.seq && !this.count && this.inside ? 'no audio' : '';
    const m = { last, why: last ? this.why || none : '' };
    this.more = false;
    this.goal = 0;
    if (!this.count) {
      this.post(m);
      return;
    }
    const b = segment({ seq: ++this.seq, time: this.sent, chans: this.pcm, count: this.count, depth });
    m.seg = b.buffer;
    m.from = this.sent / rate;
    m.to = (this.sent + this.count) / rate;
    this.count = 0;
    this.dry = 0;
    this.post(m, [b.buffer]);
  }
}

function hear(m) {
  if (m.open) {
    job = new Job(m);
    job.start();
  } else if (m.stop) {
    job = null;
  } else if (job && m.seek !== undefined) {
    job.seek(m);
  } else if (job && m.n === job.n) {
    if (m.b) {
      job.bytes(m);
    } else if (m.more) {
      job.ask(m.thin);
    }
  }
}

onmessage = (e) => {
  hear(e.data);
  setTimeout(() => postMessage({ ok: true }));
};
