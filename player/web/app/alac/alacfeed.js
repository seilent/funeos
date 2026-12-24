import { MIME } from './fmp4.js';

const LEAD_S = 20;
const LEAD_BYTES = 8 << 20;
const THIN_S = 1;
const BEHIND_S = 1;
const DROP_S = 5;
const OUT_S = 0.3;
const FRAME_S = 0.1;
const SLACK_S = 0.001;
const SEEK_MS = 300;
const TICK_MS = 2000;
const HUNG_TICKS = 5;
const STILL_TICKS = 8;
const TRIES = 3;
const PART = 65536;
const RETRY_MS = [1000, 2000, 4000];

const idle = [];
let made = 0;
let able = null;

export function can() {
  if (able === null)
    able = !!globalThis.Worker && !!globalThis.MediaSource && MediaSource.isTypeSupported(MIME);
  return able;
}

function spawn() {
  const w = new Worker(new URL('./alacwork.js', import.meta.url), { type: 'module' });
  const line = { w, owed: 0, quiet: 0, heard: false, dead: false, feed: null };
  w.onmessage = (e) => {
    line.quiet = 0;
    line.heard = true;
    if (e.data.ok)
      line.owed--;
    else if (line.feed)
      line.feed.hear(e.data);
  };
  w.onerror = (e) => {
    e.preventDefault();
    line.dead = true;
    if (line.feed)
      line.feed.broken(e.message || 'the decoder did not load');
  };
  return line;
}

export function warm() {
  if (!made && !idle.length)
    idle.push(spawn());
}

function take() {
  let line = idle.pop();
  while (line && line.dead)
    line = idle.pop();
  if (!line)
    return spawn();
  line.quiet = 0;
  line.heard = false;
  return line;
}

export class Feed {
  constructor(a, url, { from, until, led, lost, none, ahead }) {
    Object.assign(this, { a, url, until, led, lost, none, ahead });
    this.n = ++made;
    this.lo = this.hi = this.aim = from;
    this.ready = null;
    this.sb = null;
    this.segs = [];
    this.asked = false;
    this.over = false;
    this.done = false;
    this.why = '';
    this.clear = false;
    this.due = false;
    this.cap = LEAD_BYTES;
    this.net = null;
    this.still = 0;
    this.closed = false;
    this.seekT = 0;
    this.seekAt = -SEEK_MS;
    this.from = from;
    this.line = take();
    this.line.feed = this;
    this.behind = this.line.owed > 0;
    this.source = new MediaSource();
    this.src = URL.createObjectURL(this.source);
    this.source.addEventListener('sourceopen', () => {
      URL.revokeObjectURL(this.src);
      this.pump();
    }, { once: true });
    this.seeking = () => this.seek();
    this.moving = () => this.pump();
    a.addEventListener('seeking', this.seeking);
    a.addEventListener('timeupdate', this.moving);
    this.tick = setInterval(() => this.watch(), TICK_MS);
    a.src = this.src;
    if (from)
      a.currentTime = from;
    this.send({ open: true, from, until });
  }

  swap() {
    this.line.dead = true;
    this.line.feed = null;
    this.line.w.terminate();
    this.behind = false;
    this.line = spawn();
    this.line.feed = this;
    this.send({ open: true, from: this.from, until: this.until });
  }

  send(m, move) {
    this.line.owed++;
    this.line.w.postMessage(Object.assign({ n: this.n }, m), move || []);
  }

  close() {
    this.closed = true;
    this.halt();
    URL.revokeObjectURL(this.src);
    clearInterval(this.tick);
    this.a.removeEventListener('seeking', this.seeking);
    this.a.removeEventListener('timeupdate', this.moving);
    this.segs = [];
    const line = this.line;
    line.feed = null;
    if (line.dead)
      return;
    line.owed++;
    line.w.postMessage({ stop: true });
    idle.push(line);
  }

  halt() {
    clearTimeout(this.seekT);
    this.n = ++made;
    if (this.net)
      this.net.abort();
    this.net = null;
  }

  hear(m) {
    if (m.n !== this.n)
      return;
    if (m.need) {
      this.load(m.need.off, m.need.count);
      return;
    }
    if (m.ready) {
      this.ready = m.ready;
      this.pump();
      return;
    }
    this.asked = false;
    if (m.seg)
      this.segs.push(m);
    if (m.last)
      this.finish(m.why);
    else
      this.pump();
  }

  finish(why) {
    this.over = true;
    this.why = why || '';
    if (this.why)
      console.error(`alac: ${this.why}`);
    if (this.why && !this.segs.length && this.hi === this.aim)
      this.none(this.why);
    else
      this.pump();
  }

  broken(why) {
    const line = this.line;
    line.dead = true;
    line.w.terminate();
    if (this.net)
      this.net.abort();
    this.net = null;
    this.n = ++made;
    if (line.heard)
      this.finish(why);
    else
      this.lost();
  }

  watch() {
    const line = this.line;
    if (this.behind && !line.dead && !line.heard)
      this.swap();
    else if (!line.dead && line.owed > 0 && ++line.quiet >= HUNG_TICKS)
      this.broken('the decoder gave no answer');
    else if (this.net && ++this.still >= STILL_TICKS)
      this.net.abort();
  }

  seek() {
    if (!this.ready)
      return;
    const t = this.a.currentTime;
    const b = this.sb && this.sb.buffered;
    const lo = Math.max(this.lo, b && b.length ? b.start(0) : 0);
    if (!this.due && t >= lo - SLACK_S && (t <= this.hi + OUT_S || this.over && !this.why)) {
      this.pump();
      return;
    }
    this.lo = this.hi = this.aim = t;
    if (this.line.dead) {
      this.none(this.why);
      return;
    }
    const now = performance.now();
    const wait = now - this.seekAt < SEEK_MS;
    this.seekAt = now;
    this.halt();
    if (!wait) {
      this.restart(t);
      return;
    }
    this.due = true;
    this.seekT = setTimeout(() => this.restart(this.aim), SEEK_MS);
  }

  restart(t) {
    this.halt();
    this.due = false;
    this.segs = [];
    this.asked = false;
    this.over = false;
    this.done = false;
    this.why = '';
    this.clear = true;
    this.lo = this.hi = this.aim = t;
    this.send({ seek: t });
    this.pump();
  }

  out() {
    return this.ahead() || this.hi - this.a.currentTime <= OUT_S;
  }

  async load(off, count) {
    const n = this.n;
    const live = () => !this.closed && this.n === n;
    let got = 0;
    let tries = 0;
    let gone = false;
    let part = count;
    while (live()) {
      const goal = got + Math.min(count - got, part);
      const net = new AbortController();
      this.net = net;
      this.still = 0;
      try {
        const r = gone ? null : await fetch(this.url, { headers: { Range: `bytes=${off + got}-${off + goal - 1}` },
          signal: net.signal });
        gone = gone || r.status === 404;
        const m = r && /^bytes (\d+)-\d+\/(\d+)$/.exec(r.headers.get('Content-Range') || '');
        if (r && r.status === 206 && m && Number(m[1]) === off + got) {
          const size = Number(m[2]);
          count = Math.min(count, size - off);
          for (const reader = r.body.getReader(); ;) {
            const { done, value } = await reader.read();
            if (!live() || done)
              break;
            this.still = 0;
            tries = 0;
            got += value.length;
            this.send({ b: value, size, end: got >= count }, [value.buffer]);
          }
        } else {
          net.abort();
        }
      } catch (e) {
        if (live())
          console.warn(`alac: ${e.message}`);
      }
      if (!live())
        return;
      if (this.net === net)
        this.net = null;
      if (got >= count)
        return;
      if (got >= goal)
        continue;
      part = PART;
      if ((gone || ++tries >= TRIES) && this.out()) {
        this.lost();
        return;
      }
      await new Promise((go) => {
        setTimeout(go, RETRY_MS[Math.min(gone ? 0 : tries - 1, RETRY_MS.length - 1)]);
      });
    }
  }

  drop(sb, t, least) {
    const b = sb.buffered;
    if (this.done || !b.length || t - b.start(0) <= least)
      return false;
    sb.remove(0, t - BEHIND_S);
    this.lo = t - BEHIND_S + FRAME_S;
    return true;
  }

  pump() {
    if (this.closed || !this.ready || this.due || this.source.readyState === 'closed')
      return;
    if (!this.sb) {
      this.sb = this.source.addSourceBuffer(MIME);
      this.source.duration = this.ready.length;
      this.sb.addEventListener('updateend', this.moving);
      this.sb.appendBuffer(this.ready.init);
      this.ask();
      return;
    }
    const sb = this.sb;
    const t = this.a.currentTime;
    if (sb.updating)
      return;
    if (this.clear) {
      this.clear = false;
      if (sb.buffered.length) {
        sb.remove(0, Infinity);
        this.ask();
        return;
      }
    }
    if (this.drop(sb, t, DROP_S))
      return;
    const s = this.segs[0];
    if (s) {
      try {
        sb.appendBuffer(s.seg);
      } catch (e) {
        if (e.name !== 'QuotaExceededError') {
          console.error(`alac: ${e.message}`);
          return;
        }
        if (!this.drop(sb, t, BEHIND_S))
          this.cap = Math.max(1, (this.hi - t) * this.ready.each);
        return;
      }
      this.segs.shift();
      this.lo = Math.min(this.lo, s.from);
      this.hi = s.to;
    } else if (this.over && !this.done) {
      this.done = true;
      if (this.source.readyState === 'open')
        this.source.endOfStream();
      this.led();
      return;
    }
    this.ask();
  }

  ask() {
    const lead = this.hi - this.a.currentTime;
    if (this.asked || this.over || this.segs.length || lead >= LEAD_S || lead * this.ready.each >= this.cap)
      return;
    this.asked = true;
    this.send({ more: true, thin: lead < THIN_S });
  }
}
