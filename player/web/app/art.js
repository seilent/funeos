import * as L from './link.js';
import { concat } from './bytes.js';
import { zoom } from './ui/dom.js';
import * as themes from './ui/themes.js';

const FLIGHT = 2;
const KEEP = 400;
const STEPS = [64, 96, 128, 192, 256, 384, 512];
const NONE = 0;
const BUSY = 1;
const AGAIN_MS = 5000;
const SAME = 2;
const STALE = 3;

export function itemKey(s) {
  return s.track !== undefined ? s.track : s.phoneFile !== undefined ? 'p' + s.phoneFile :
    s.service ? 's' + s.service + ':' + s.serviceKey : undefined;
}

class SvcArt {
  constructor(s) {
    this.body = { service: s.service, serviceKey: s.serviceKey };
    this.name = itemKey(s);
  }

  toString() {
    return this.name;
  }
}

export function artOf(s) {
  return s.track === undefined && s.service ? new SvcArt(s) : s.track;
}

function side(px, dpr) {
  const want = Math.ceil(px * (dpr || 1));
  const step = STEPS.find((s) => s >= want) || STEPS[STEPS.length - 1];
  return Math.max(L.C.artMinPx, Math.min(L.C.artMaxPx, step));
}

export class Art {
  constructor(app) {
    this.app = app;
    this.cache = new Map();
    this.wait = new Map();
    this.queue = [];
    this.busy = 0;
    this.gen = 0;
    this.ears = new Set();
    this.later = new Set();
    this.timer = 0;
    this.lib = undefined;
    this.snap = undefined;
    this.watch();
    themes.onScale(() => {
      for (const fn of this.ears)
        fn();
    });
    app.on('STATE', (s) => this.state(s));
  }

  state(s) {
    if (s.snapRev !== undefined)
      this.snap = s.snapRev;
    if (s.libRev === this.lib)
      return;
    this.lib = s.libRev;
    this.again();
  }

  again() {
    clearTimeout(this.timer);
    this.timer = 0;
    if (!this.later.size)
      return;
    this.later.clear();
    for (const fn of this.ears)
      fn();
  }

  watch() {
    this.dpr = globalThis.devicePixelRatio || 1;
    if (!globalThis.matchMedia)
      return;
    const mq = matchMedia('(resolution: ' + this.dpr + 'dppx)');
    const moved = () => {
      mq.removeEventListener('change', moved);
      this.watch();
      for (const fn of this.ears)
        fn();
    };
    mq.addEventListener('change', moved);
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  want(px) {
    return side(px, this.dpr * zoom());
  }

  key(track, px) {
    return String(track) + ':' + this.want(px);
  }

  peek(track, px) {
    const c = this.cache.get(this.key(track, px));
    return c && c.snap === this.snap ? c.url : undefined;
  }

  get(track, px) {
    if (track === undefined || track === null)
      return Promise.resolve(null);
    const k = this.key(track, px);
    const c = this.cache.get(k);
    if (c && c.snap === this.snap) {
      this.cache.delete(k);
      this.cache.set(k, c);
      return Promise.resolve(c.url);
    }
    if (this.wait.has(k))
      return this.wait.get(k).p;
    let done;
    const p = new Promise((resolve) => {
      done = resolve;
    });
    this.wait.set(k, { p, done });
    this.queue.push({ k, track, px: this.want(px), have: c && c.url ? c.crc : undefined, snap: this.snap });
    this.pump();
    return p;
  }

  forget() {
    this.gen++;
    this.queue = [];
    this.later.clear();
    for (const w of this.wait.values())
      w.done(null);
    this.wait.clear();
    for (const c of this.cache.values())
      if (c.url)
        URL.revokeObjectURL(c.url);
    this.cache.clear();
  }

  pump() {
    while (this.busy < FLIGHT && this.queue.length) {
      const j = this.queue.pop();
      const gen = this.gen;
      this.busy++;
      this.load(j).then((got) => {
        this.busy--;
        const url = typeof got === 'string' ? got : null;
        if (gen !== this.gen) {
          if (url)
            URL.revokeObjectURL(url);
          this.pump();
          return;
        }
        const w = this.wait.get(j.k);
        this.wait.delete(j.k);
        let out = url;
        if (got === SAME) {
          const c = this.cache.get(j.k);
          out = c ? c.url : null;
          if (c)
            this.keep(j.k, c.url, c.crc);
        } else if (url || (got === NONE && !(j.track instanceof SvcArt))) {
          this.keep(j.k, url, j.crc);
        } else if (got === BUSY) {
          this.later.add(j.k);
          this.timer = this.timer || setTimeout(() => this.again(), AGAIN_MS);
        }
        if (w)
          w.done(out);
        if (got === STALE && j.snap !== this.snap)
          for (const fn of this.ears)
            fn();
        this.pump();
      });
    }
  }

  keep(k, url, crc) {
    const was = this.cache.get(k);
    if (was && was.url && was.url !== url)
      URL.revokeObjectURL(was.url);
    this.cache.delete(k);
    this.cache.set(k, { url, crc, snap: this.snap });
    while (this.cache.size > KEEP) {
      const [old, c] = this.cache.entries().next().value;
      this.cache.delete(old);
      if (c.url)
        URL.revokeObjectURL(c.url);
    }
  }

  async load(j) {
    let crc;
    let total = 0;
    let parts = [];
    let got = 0;
    for (let tries = 0; tries < 3;) {
      const body = Object.assign({ offset: got }, j.track instanceof SvcArt ? j.track.body : { track: j.track, px: j.px });
      if (got)
        body.have = crc;
      else if (j.have !== undefined)
        body.have = j.have;
      let r;
      try {
        r = await this.app.request('ART_GET', body);
      } catch (e) {
        return e.code === L.E.notFound ? NONE : e.code === L.E.busy ? BUSY : e.code === L.E.staleRev ? STALE : null;
      }
      if ((r.offset || 0) === 0 && r.crc !== undefined) {
        if (got)
          tries++;
        crc = r.crc;
        total = r.total || 0;
        parts = [];
        got = 0;
      }
      if (!r.data || !r.data.length)
        return !got && j.have !== undefined && crc === j.have ? SAME : null;
      parts.push(r.data);
      got += r.data.length;
      if (got >= total) {
        j.crc = crc;
        return URL.createObjectURL(new Blob([concat(...parts)], { type: 'image/jpeg' }));
      }
    }
    return null;
  }
}
