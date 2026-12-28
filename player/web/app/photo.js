import * as L from './link.js';
import { hex } from './bytes.js';

const KEEP = 6;
const BUSY_MS = [1000, 3000, 9000];
const MOST = 2560;

async function fitted(blob, w, h) {
  const k = MOST / Math.max(w, h, 1);
  if (k >= 1)
    return blob;
  const url = URL.createObjectURL(blob);
  try {
    const img = new Image();
    img.src = url;
    await img.decode();
    const c = document.createElement('canvas');
    c.width = Math.round(w * k);
    c.height = Math.round(h * k);
    c.getContext('2d').drawImage(img, 0, 0, c.width, c.height);
    return await new Promise((resolve) => c.toBlob(resolve, 'image/jpeg', 0.9)) || blob;
  } catch (e) {
    return blob;
  } finally {
    URL.revokeObjectURL(url);
  }
}

export function artistsOf(s) {
  const names = !s.browser && s.artists && s.artists.length ? s.artists : [s.artist];
  return [...new Set(names.filter(Boolean))];
}

export class Photos {
  constructor(app) {
    this.app = app;
    this.kept = new Map();
    this.wait = new Map();
    this.gen = 0;
  }

  get(name) {
    if (!this.wait.has(name))
      this.wait.set(name, this.load(name, this.gen));
    const p = this.wait.get(name);
    const done = () => {
      if (this.wait.get(name) === p)
        this.wait.delete(name);
    };
    p.then(done, done);
    return p;
  }

  forget() {
    this.gen++;
    this.wait.clear();
    for (const p of this.kept.values())
      URL.revokeObjectURL(p.url);
    this.kept.clear();
  }

  keep(name, p) {
    this.kept.delete(name);
    this.kept.set(name, p);
    while (this.kept.size > KEEP) {
      const [old, o] = this.kept.entries().next().value;
      this.kept.delete(old);
      URL.revokeObjectURL(o.url);
    }
    return p;
  }

  drop(name) {
    const was = this.kept.get(name);
    this.kept.delete(name);
    if (was)
      URL.revokeObjectURL(was.url);
    return null;
  }

  async load(name, gen) {
    for (let tries = 0; ; tries++) {
      const was = this.kept.get(name);
      let r;
      try {
        r = await this.app.request('PHOTO_GET', was ? { artist: name, have: was.crc } : { artist: name });
      } catch (e) {
        if (gen !== this.gen)
          return null;
        if (e.code === L.E.notFound)
          return this.drop(name);
        if (e.code !== L.E.busy || tries >= BUSY_MS.length)
          return was || null;
        await new Promise((resolve) => setTimeout(resolve, BUSY_MS[tries]));
        if (gen !== this.gen)
          return null;
        continue;
      }
      if (gen !== this.gen)
        return null;
      if (!r.stream)
        return was ? this.keep(name, was) : null;
      const blob = await fetch('/s/' + hex(r.stream)).then((a) => (a.ok ? a.blob() : null)).catch(() => null);
      if (gen !== this.gen)
        return null;
      if (!blob || blob.size !== r.size)
        return was || null;
      const small = await fitted(blob, r.w || 0, r.h || 0);
      if (gen !== this.gen)
        return null;
      this.drop(name);
      return this.keep(name, { url: URL.createObjectURL(small), crc: r.crc, w: r.w || 0, h: r.h || 0, x: r.focusX, y: r.focusY,
        credit: r.credit || '' });
    }
  }
}
