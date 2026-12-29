import * as L from './link.js';

export const SKIP_MS = 30000;
const PAGE = 100;
const BACKOFF = String(L.C.backoffMs).split(',').map(Number);
const LISTS = new Set(['playlists', 'favorites', 'through', 'disliked']);

export function revs(app, view) {
  const s = app.state || {};
  const o = {};
  if (s.snapRev !== undefined)
    o.snapRev = s.snapRev;
  if (LISTS.has(view) && s.libRev !== undefined)
    o.libRev = s.libRev;
  return o;
}

function source(view, parent) {
  const o = { view };
  if (parent)
    o.parent = parent;
  return o;
}

export class Pages {
  constructor(app, view, parent = '', page = PAGE) {
    this.app = app;
    this.view = view;
    this.parent = parent;
    this.page = page;
    this.rows = [];
    this.total = null;
    this.asked = new Set();
    this.loaded = new Set();
    this.ears = new Set();
    this.gone = false;
    this.stale = false;
    this.pinned = null;
    this.tries = 0;
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  changed() {
    for (const fn of this.ears)
      fn(this);
  }

  drop() {
    this.gone = true;
    const ears = [...this.ears];
    this.ears.clear();
    for (const fn of ears)
      fn(this);
  }

  get(i) {
    if (this.rows[i] === undefined && (this.total === null || i < this.total))
      this.want(Math.floor(i / this.page) * this.page);
    return this.rows[i];
  }

  pin() {
    this.pinned = revs(this.app, this.view);
    return this;
  }

  start() {
    this.want(0);
    return this;
  }

  want(at) {
    if (this.asked.has(at) || this.gone || this.stale || this.error)
      return;
    this.asked.add(at);
    this.fetch(at);
  }

  async fetch(at) {
    const end = at + this.page;
    let from = at;
    while (!this.gone && from < end && (this.total === null || from < this.total)) {
      const off = this.app.on('LIB', (b) => this.take(b, from, end));
      let r;
      try {
        r = await this.app.request('LIB_GET', Object.assign(source(this.view, this.parent),
          { offset: from, count: end - from }, this.pinned || revs(this.app, this.view)));
      } catch (e) {
        off();
        this.failed(at, e);
        return false;
      }
      off();
      this.tries = 0;
      this.held = null;
      const next = r.next !== undefined ? r.next : end;
      if (next <= from)
        break;
      from = next;
    }
    this.loaded.add(at);
    this.changed();
    return true;
  }

  take(b, from, end) {
    if (this.gone || b.view !== this.view || (b.parent || '') !== this.parent)
      return;
    const at = b.offset || 0;
    if (at < from || at >= end)
      return;
    if (b.total !== undefined)
      this.total = b.total;
    if (at === 0 && b.section)
      this.sections = b.section;
    const rows = b.row || [];
    for (let i = 0; i < rows.length; i++)
      this.rows[at + i] = rows[i];
  }

  failed(at, e) {
    this.asked.delete(at);
    if (this.gone)
      return;
    if (e.code === L.E.busy) {
      this.held = e;
      this.changed();
      const ms = BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)];
      this.asked.add(at);
      setTimeout(() => {
        this.asked.delete(at);
        this.want(at);
      }, ms);
      return;
    }
    if (e.code === L.E.staleRev) {
      this.stale = true;
      this.changed();
      return;
    }
    this.error = e;
    this.changed();
  }

  all() {
    return this.range(0, Infinity);
  }

  async range(from, to) {
    let at = Math.floor(from / this.page) * this.page;
    while (!this.gone && !this.stale && !this.error && at < to && (this.total === null || at < this.total)) {
      if (this.loaded.has(at)) {
        at += this.page;
        continue;
      }
      if (!this.asked.has(at)) {
        this.asked.add(at);
        if (await this.fetch(at) && this.rows[at] === undefined) {
          if (this.total === null || at < this.total)
            this.error = { why: 'the list did not load' };
          break;
        }
        continue;
      }
      await new Promise((resolve) => {
        const off = this.on(() => {
          off();
          resolve();
        });
      });
    }
    return this.rows;
  }
}
