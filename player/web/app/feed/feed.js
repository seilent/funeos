const MPEG = 'audio/mpeg';
const boxed = (codec) => `audio/mp4; codecs="${codec}"`;
const MIMES = { mp3: [MPEG, boxed('mp3')], aac: [boxed('mp4a.40.2')] };

const LEAD_S = 20;
const LOSSY_S = 60;
const LEAD_BYTES = 8 << 20;
const THIN_S = 1;
const BEHIND_S = 1;
const DROP_S = 5;
const OUT_S = 0.3;
const FRAME_S = 0.1;
const SLACK_S = 0.001;
const EDGE_S = 0.02;
const LATE_S = 2.5;
const SEEK_MS = 300;
const TICK_MS = 2000;
const HUNG_TICKS = 5;
const STILL_TICKS = 8;
const TRIES = 3;
const PART = 65536;
const RETRY_MS = [1000, 2000, 4000];

const idle = [];
let made = 0;
const mimes = new Map();

function mimeOf(kind) {
  if (!mimes.has(kind)) {
    const list = globalThis.Worker && globalThis.MediaSource ? MIMES[kind] || [boxed('flac')] : [];
    mimes.set(kind, list.find((m) => MediaSource.isTypeSupported(m)) || '');
  }
  return mimes.get(kind);
}

export const can = (kind) => !!mimeOf(kind);

function spawn() {
  const w = new Worker(new URL('./work.js', import.meta.url), { type: 'module' });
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

class Part {
  constructor(feed, song, exact) {
    Object.assign(this, song);
    this.feed = feed;
    this.exact = exact;
    this.n = ++made;
    this.hi = this.aim = this.from;
    this.offset = exact ? null : 0;
    this.at = exact ? null : this.from;
    this.ready = null;
    this.segs = [];
    this.asked = false;
    this.over = false;
    this.done = false;
    this.end = 0;
    this.why = '';
    this.net = null;
    this.still = 0;
    this.closed = false;
    this.line = take();
    this.line.feed = this;
    this.behind = this.line.owed > 0;
    this.open();
  }

  open() {
    const { kind, from, until, dur, exact } = this;
    this.send({ open: true, kind, from, until, dur, exact, raw: this.feed.mime === MPEG });
  }

  swap() {
    this.line.dead = true;
    this.line.feed = null;
    this.line.w.terminate();
    this.behind = false;
    this.line = spawn();
    this.line.feed = this;
    this.open();
  }

  send(m, move) {
    this.line.owed++;
    this.line.w.postMessage(Object.assign({ n: this.n }, m), move || []);
  }

  close() {
    this.closed = true;
    this.halt();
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
    if (m.plain) {
      this.plain();
      return;
    }
    if (m.ready) {
      this.ready = m.ready;
      this.feed.pump();
      return;
    }
    this.asked = false;
    if (m.seg)
      this.segs.push(m);
    if (m.last)
      this.finish(m.why, m.end);
    else
      this.feed.pump();
  }

  finish(why, end) {
    this.over = true;
    this.why = why || '';
    this.end = end === undefined ? this.segs.length ? this.segs[this.segs.length - 1].to : this.hi : end;
    if (this.why)
      console.error(`feed: ${this.why}`);
    if (this.why && !this.segs.length && this.hi === this.aim)
      this.none(this.why);
    else
      this.feed.pump();
  }

  broken(why) {
    const line = this.line;
    line.dead = true;
    line.w.terminate();
    this.halt();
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

  restart(t) {
    this.halt();
    this.segs = [];
    this.asked = false;
    this.over = false;
    this.done = false;
    this.why = '';
    this.hi = this.aim = t;
    this.send({ seek: t });
  }

  lead() {
    return this.offset === null ? 0 : this.offset + this.hi - this.feed.a.currentTime;
  }

  out() {
    return this.ahead() || this.lead() <= OUT_S;
  }

  ask(on) {
    const lead = this.lead();
    if (this.asked || this.over || this.segs.length || lead >= this.feed.far || lead * this.ready.each >= this.feed.cap)
      return;
    this.asked = true;
    this.send({ more: true, thin: lead < THIN_S, on });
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
          console.warn(`feed: ${e.message}`);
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
}

export class Feed {
  constructor(a, song) {
    this.a = a;
    this.mime = mimeOf(song.kind);
    this.far = MIMES[song.kind] ? LOSSY_S : LEAD_S;
    this.sb = null;
    this.fed = null;
    this.lo = song.from;
    this.clear = null;
    this.due = false;
    this.cap = LEAD_BYTES;
    this.closed = false;
    this.seekT = 0;
    this.seekAt = -SEEK_MS;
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
    this.tick = setInterval(() => this.parts.forEach((p) => p.watch()), TICK_MS);
    a.src = this.src;
    if (song.from)
      a.currentTime = song.from;
    this.parts = [new Part(this, song, false)];
  }

  get done() {
    return this.parts.every((p) => p.done);
  }

  get why() {
    return this.parts[0].why;
  }

  get join() {
    return this.parts.length > 1 ? this.parts[1].at : null;
  }

  takes(kind) {
    return !this.why && mimeOf(kind) === this.mime;
  }

  add(song) {
    this.parts.push(new Part(this, song, true));
  }

  cut() {
    if (this.parts.length < 2)
      return;
    const p = this.parts.pop();
    p.close();
    if (p.at !== null && (this.clear === null || p.at < this.clear))
      this.clear = p.at;
    if (this.fed === p)
      this.fed = null;
    this.pump();
  }

  turn() {
    this.parts.shift().close();
    this.cap = LEAD_BYTES;
    return this.parts[0].offset;
  }

  close() {
    this.closed = true;
    clearTimeout(this.seekT);
    this.parts.forEach((p) => p.close());
    URL.revokeObjectURL(this.src);
    clearInterval(this.tick);
    this.a.removeEventListener('seeking', this.seeking);
    this.a.removeEventListener('timeupdate', this.moving);
  }

  seek() {
    const p = this.parts[0];
    if (!p.ready)
      return;
    const t = this.a.currentTime;
    const b = this.sb && this.sb.buffered;
    const lo = Math.max(this.lo, b && b.length ? b.start(0) : 0);
    if (!this.due && t >= lo - SLACK_S && (t <= p.offset + p.hi + OUT_S || p.over && !p.why)) {
      this.pump();
      return;
    }
    p.halt();
    p.hi = p.aim = Math.max(t - p.offset, 0);
    this.lo = t;
    if (p.line.dead) {
      p.none(p.why);
      return;
    }
    const now = performance.now();
    const wait = now - this.seekAt < SEEK_MS;
    this.seekAt = now;
    clearTimeout(this.seekT);
    this.due = true;
    if (wait)
      this.seekT = setTimeout(() => this.restart(), SEEK_MS);
    else
      this.restart();
  }

  restart() {
    const [p, next] = this.parts;
    this.due = false;
    this.clear = 0;
    this.fed = null;
    p.restart(p.aim);
    if (next && next.line.dead) {
      next.none(next.why);
    } else if (next && next.at !== null) {
      next.offset = next.at = null;
      next.restart(next.from);
    }
    this.pump();
  }

  drop(t, least) {
    const b = this.sb.buffered;
    if (this.source.readyState !== 'open' || !b.length || t - b.start(0) <= least)
      return false;
    this.sb.remove(0, t - BEHIND_S);
    this.lo = t - BEHIND_S + FRAME_S;
    return true;
  }

  fits(p, last) {
    const { rate, clock, channels, loose, rough } = p.ready;
    const alike = rate === this.rate && clock === this.clock && (channels === this.channels || channels === 1);
    return alike && !loose && !last.ready.loose && !(rough && p.from > 0) && !(last.ready.rough && last.aim > EDGE_S);
  }

  place(p) {
    const { sb, fed } = this;
    const i = this.parts.indexOf(p);
    const last = i ? this.parts[i - 1] : null;
    const on = !!last && !!last.until && last.until === p.from && !!p.ready.key && p.ready.key === last.ready.key;
    if (p.offset === null) {
      const at = last.offset + last.end;
      if (at - this.a.currentTime < LATE_S || !this.fits(p, last)) {
        this.parts.pop();
        p.close();
        this.pump();
        p.apart();
        return true;
      }
      p.at = at;
      p.offset = on ? last.offset : at - p.ready.first;
    }
    p.on = on;
    if (on && fed === last) {
      p.begun = true;
      this.fed = p;
      return false;
    }
    sb.timestampOffset = p.offset - p.ready.lead;
    sb.appendWindowStart = 0;
    const ends = p.ready.trim && !(p.ready.rough && p.aim > EDGE_S);
    sb.appendWindowEnd = ends ? p.offset + p.ready.length : Infinity;
    sb.appendWindowStart = p.exact && !on ? p.at : 0;
    p.begun = !!p.ready.init;
    if (!p.begun || this.put(p.ready.init, p))
      this.fed = p;
    return p.begun;
  }

  put(b, p) {
    try {
      this.sb.appendBuffer(b);
      return true;
    } catch (e) {
      if (e.name !== 'QuotaExceededError')
        console.error(`feed: ${e.message}`);
      else if (!this.drop(this.a.currentTime, BEHIND_S))
        this.cap = Math.max(1, p.lead() * p.ready.each);
      return false;
    }
  }

  pump() {
    if (this.closed || this.due || this.source.readyState === 'closed')
      return;
    const p = this.parts.find((x) => !x.done) || this.parts[this.parts.length - 1];
    if (!this.sb) {
      if (!p.ready)
        return;
      this.sb = this.source.addSourceBuffer(this.mime);
      this.source.duration = p.ready.length;
      this.rate = p.ready.rate;
      this.clock = p.ready.clock;
      this.channels = p.ready.channels;
      this.sb.addEventListener('updateend', this.moving);
      const from = this.a.currentTime;
      if (Math.abs(from - p.aim) > SLACK_S) {
        this.lo = from;
        p.restart(from);
      }
    }
    const sb = this.sb;
    const t = this.a.currentTime;
    if (sb.updating)
      return;
    if (this.clear !== null) {
      const from = this.clear;
      this.clear = null;
      if (sb.buffered.length && sb.buffered.end(sb.buffered.length - 1) > from) {
        sb.remove(from, Infinity);
        return;
      }
    }
    if (this.drop(t, DROP_S))
      return;
    if (p.done) {
      if (this.source.readyState === 'open')
        this.source.endOfStream();
      return;
    }
    if (!p.ready)
      return;
    if (this.fed !== p && this.place(p))
      return;
    const all = p.offset + (p.until ? Math.min(p.until, p.ready.length) : p.ready.length);
    if (this.source.readyState === 'open' && this.source.duration < all)
      this.source.duration = all;
    const s = p.segs[0];
    if (s) {
      if (!p.begun)
        sb.timestampOffset = p.offset + s.from;
      if (!this.put(s.seg, p))
        return;
      p.begun = true;
      p.segs.shift();
      this.lo = Math.min(this.lo, p.offset + s.from);
      p.hi = s.to;
    } else if (p.over) {
      p.done = true;
      this.pump();
      p.led();
      return;
    }
    p.ask(p.on);
  }
}
