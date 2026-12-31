import * as L from '../link.js';
import * as card from '../card.js';
import * as codec from '../codec.js';
import { utf8, hex } from '../bytes.js';
import { el, add, clear, place, icon } from './dom.js';
import { ROW, keyed, scrollbar, pair } from './list.js';
import * as themes from './themes.js';
import { walk, picked, entries, TooMany } from '../upload/walk.js';
import { plan, musicDir } from '../upload/plan.js';
import {
  ROOTS, fold, join, split, pathWhy, nameWhy, locked, depthWhy, internal, rel, root,
} from '../upload/names.js';
import { PLAYING } from '../upload/run.js';
import { SLEEPS, PLAYS } from '../player.js';
import { clock } from './transport.js';

const KINDS = ['music', 'playlists', 'lyrics', 'art', 'parts', 'books', 'other', 'trash'];
const BOARDS = { a105: 'NW-A105', pb: 'Pocket Block' };
const LOW = 0.05;
const PROG_MS = 10000;
const FILL_MIN = 150;
const SPARE = 8;
const GAUGE_W = 495;
const PICK_ROW = 22;
const PATH_ROW = 20;
const TYPES = {
  flac: 'FLAC audio', mp3: 'MP3 audio', m4a: 'AAC audio', aac: 'AAC audio', ogg: 'Ogg audio', opus: 'Opus audio',
  wav: 'WAV audio', aif: 'AIFF audio', aiff: 'AIFF audio', dsf: 'DSD audio', dff: 'DSD audio', ape: 'APE audio',
  wv: 'WavPack audio', cue: 'Cue sheet', jpg: 'Image', jpeg: 'Image', png: 'Image', lrc: 'Lyrics', ttml: 'Lyrics',
  yrc: 'Lyrics', qrc: 'Lyrics', m3u8: 'Playlist', m3u: 'Playlist', m4b: 'Audiobook', txt: 'Text',
};
const DOWN = ['error', 'unfinished'];
const STATES = { queued: 'queued', active: 'uploading', done: 'done', failed: 'failed', cancelled: 'cancelled' };
const WHY = {
  overCap: 'more than ' + L.C.fileOpMax + ' files: move its folders one at a time',
  locked: 'a name the device keeps for itself',
  busy: 'in use by the player',
  notFound: 'not found',
  exists: 'already there',
  io: 'card error',
  badName: 'a name the card does not take',
  nested: 'inside another selected item',
  intoSelf: 'cannot go into itself',
  cueSub: 'part of a cue image: change the image',
  notMade: 'not made by this upload',
};

function type(name) {
  const m = /\.([^.]+)$/.exec(name);
  return (m && TYPES[m[1].toLowerCase()]) || 'File';
}

function mib(n) {
  return card.size(Number(n || 0) * 1048576);
}

function battery(s) {
  return s.battery + ' %' + (s.charging ? ', charging' : '');
}

function link(text, fn) {
  return pressed(el('span', 'link f-sb9', text), fn);
}

function pressed(l, fn) {
  l.tabIndex = 0;
  l.onclick = fn;
  l.onkeydown = (e) => {
    if (e.key === 'Enter' || e.key === ' ') {
      e.preventDefault();
      fn();
    }
  };
  return l;
}

function button(text, fn) {
  const b = el('button', 'btn f-b7 press', text);
  b.onclick = fn;
  return b;
}

function dlgButton(text, fn) {
  const b = el('button', 'btn big f-b8 press', text);
  b.onclick = fn;
  return b;
}

function many(body, n, make, top, held, moved) {
  const head = el('div', 'pad');
  const foot = el('div', 'pad');
  const shown = new Map([[0, make(0)]]);
  add(body, head, shown.get(0), foot);
  const pitch = foot.offsetTop - shown.get(0).offsetTop;
  const gap = pitch - shown.get(0).offsetHeight;
  const size = (pad, rows) => {
    pad.style.display = rows ? '' : 'none';
    place(pad, null, null, null, rows * pitch - gap);
  };
  const paint = () => {
    const a = Math.max(0, Math.min(n - 1, Math.floor(body.scrollTop / pitch) - SPARE));
    const b = Math.min(n, Math.ceil((body.scrollTop + body.clientHeight) / pitch) + SPARE);
    for (const [i, r] of shown) {
      const out = i < a || i >= b;
      r.style.display = out ? 'none' : '';
      if (out && !held(i)) {
        r.remove();
        shown.delete(i);
      }
    }
    let next = foot;
    for (let i = b - 1; i >= a; i--) {
      if (!shown.has(i))
        shown.set(i, make(i));
      if (shown.get(i).nextSibling !== next)
        body.insertBefore(shown.get(i), next);
      next = shown.get(i);
    }
    size(head, a);
    size(foot, n - b);
  };
  size(foot, n - 1);
  body.scrollTop = top + moved * pitch;
  paint();
  body.addEventListener('scroll', paint);
  new ResizeObserver(paint).observe(body);
}

export function board(key) {
  return BOARDS[key] || String(key || '').toUpperCase();
}

export class Device {
  constructor(app) {
    this.app = app;
    this.pivot = 'device';
    this.host = null;
    this.listing = null;
    this.sel = new Set();
    this.tsel = new Set();
    this.selDir = '';
    this.store = [null, null];
    this.storing = [null, null];
    this.pick = undefined;
    this.held = null;
    this.busy = false;
    this.count = '';
    this.seq = 0;
    this.loading = false;
    this.again = false;
    this.refusedPlaying = false;
    this.upAt = 0;
    this.uqAt = 0;
    this.uqT = 0;
    this.uqTick = 0;
    this.progT = 0;
    app.uploads.on(() => {
      this.uqSoon();
      const b = app.uploads.batch;
      const at = b && ['done', 'cancelled'].includes(b.state) ? b.endAt || 0 : 0;
      const ended = at && at !== this.upAt;
      this.upAt = at;
      if (ended)
        this.refresh('card', 'trash');
      if (this.noteBox && this.noteBox.isConnected)
        this.drawNote();
    });
    app.player.on(() => {
      this.refresh('queue');
    });
    app.on('STATE', (s) => this.state(s));
    for (const t of ['dragend', 'drop', 'dragleave'])
      addEventListener(t, () => setTimeout(() => this.settle()));
    app.on('lost', () => {
      this.sel.clear();
      this.tsel.clear();
      this.store = [null, null];
      this.storing = [null, null];
      this.held = null;
      this.revs = undefined;
      this.figs = undefined;
      this.refusedPlaying = false;
      if (this.clashGone)
        this.clashGone();
    });
  }

  state(s) {
    if (!s.playing) {
      this.refusedPlaying = false;
      if (this.held && !this.busy) {
        const h = this.held;
        this.held = null;
        this.cardOp(h.what, h.kind, h.base, h.paths, h.rev, h.from);
      }
    }
    const revs = s.libRev + ':' + s.snapRev;
    const area = this.area();
    if (this.revs !== undefined && revs !== this.revs)
      this.refresh('card', 'trash', ...(area ? ['summary'] : []));
    this.revs = revs;
    const figs = s.cardFreeMiB + ':' + s.cardTotalMiB;
    if (this.figs !== undefined && figs !== this.figs && (!area || !this.figs.endsWith(':' + s.cardTotalMiB)))
      this.refresh('summary');
    this.figs = figs;
    if (this.batt && this.batt.isConnected)
      this.batt.textContent = battery(s);
    this.drawWork();
    this.uqSoon();
  }

  refresh(...subs) {
    const at = this.sub(this.args());
    if (!this.on() || !subs.includes(at))
      return;
    const d = this.app.drag;
    const runs = this.busy && (at === 'card' || at === 'trash');
    if (this.loading || runs || d.cur || d.frame.classList.contains('drag-ext')) {
      this.again = true;
      return;
    }
    const rows = this.box && this.box.querySelector('.sheet .rows');
    this.keepTop = rows ? rows.scrollTop : 0;
    this.redraw();
  }

  start() {
    this.loading = true;
    return ++this.seq;
  }

  loaded() {
    this.loading = false;
    this.settle();
  }

  settle() {
    if (!this.again || this.loading)
      return;
    this.again = false;
    this.refresh(this.sub(this.args()));
  }

  kept(hold) {
    const rows = hold.querySelector('.sheet .rows');
    if (rows && this.keepTop)
      rows.scrollTop = this.keepTop;
    this.keepTop = 0;
  }

  args() {
    const c = this.app.shell.cur;
    return c && c.page === 'device' ? c.args : {};
  }

  area(args = this.args()) {
    if (!card.both(this.app))
      return false;
    if (args.dir)
      return internal(args.dir);
    if (args.internal !== undefined)
      return args.internal;
    return this.pick === undefined ? ['out', ...DOWN].includes((this.app.state || {}).card) : this.pick;
  }

  dir(args) {
    return args.dir || root(this.area(args));
  }

  route(sub, area, dir) {
    const args = { sub };
    if (dir !== undefined)
      args.dir = dir;
    if (card.both(this.app))
      args.internal = area;
    return args;
  }

  settled(args) {
    if (card.both(this.app) && (this.pick !== undefined || args.dir || args.internal !== undefined ||
      (this.app.state || {}).card !== undefined))
      this.pick = args.internal = this.area(args);
  }

  other(e) {
    const args = this.args();
    if (e.code !== L.E.noCard || !this.on() || !card.both(this.app) || args.internal !== undefined || this.area(args))
      return false;
    this.pick = args.internal = true;
    this.redraw();
    return true;
  }

  label() {
    return card.both(this.app) ? 'files' : 'card files';
  }

  roots(area, deep) {
    const box = el('div', 'crumbs f-sb9');
    for (const at of [false, true]) {
      const s = el('span', 'root ' + (at !== area ? 'go' : deep ? 'on go' : 'on'), ROOTS[Number(at)]);
      if (at !== area) {
        const sub = this.sub(this.args());
        pressed(s, () => {
          this.sel.clear();
          this.tsel.clear();
          this.app.shell.go('device', this.route(sub, at, sub === 'card' ? root(at) : undefined));
        });
      } else if (deep) {
        pressed(s, () => this.cd(root(at)));
        this.app.drag.target(s, this.dirTarget(root(at)));
      }
      box.appendChild(s);
    }
    return box;
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'device';
  }

  subs() {
    const trash = (b) => this.app.drag.target(b, {
      accept: (c) => !!c.drag && c.drag.kind === 'files',
      drop: (c) => this.toTrash(c.drag.paths),
    });
    const all = [['summary', 'summary'], ['card', this.label()], ['trash', 'trash'], ['queue', 'browser queue']];
    return all.filter(([k]) => card.on(this.app) || k === 'summary' || k === 'queue').map(([k, label]) =>
      [k, label, () => this.app.shell.go('device',
        this.route(k, this.area(), k === 'card' ? this.dir(this.args()) : undefined)),
        k === 'trash' ? trash : null]);
  }

  sub(args) {
    return args.sub || 'summary';
  }

  drop() {
    if (this.held)
      this.app.fail(this.held.what, { why: PLAYS });
    this.held = null;
  }

  leave(page) {
    this.host = null;
    this.sel.clear();
    this.tsel.clear();
    if (page !== 'device')
      this.drop();
  }

  redraw() {
    if (this.on())
      this.app.shell.render(false);
  }

  render(host, args, entering) {
    this.host = host;
    this.settled(args);
    const dev = el('div', 'dev');
    host.appendChild(dev);
    this.box = dev;
    const name = el('div', 'devname f-caps30');
    const nm = el('span', 'nm', this.app.devName || '');
    nm.dir = 'auto';
    nm.title = 'rename';
    nm.tabIndex = 0;
    nm.onclick = () => this.rename();
    nm.onkeydown = (e) => {
      if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        this.rename();
      }
    };
    dev.appendChild(add(name, nm));
    this.workBox = el('div', 'devwork');
    dev.appendChild(this.workBox);
    this.drawWork();
    const s = this.sub(args);
    if (!card.on(this.app)) {
      dev.appendChild(el('div', 'note f-z10', 'Card files are not available on this device.'));
      if (s === 'card' || s === 'trash')
        return;
    }
    if (s === 'summary')
      this.summary(dev);
    else if (s === 'card')
      this.files(dev, this.dir(args), entering);
    else if (s === 'trash')
      this.trash(dev, entering);
    else
      this.queue(dev, entering);
  }

  async rename() {
    const app = this.app;
    app.shell.dialog((box, close) => {
      const input = el('input', 'edit');
      input.maxLength = L.C.webLabelMaxBytes;
      input.value = app.devName || '';
      place(input, null, null, 270);
      const err = el('div', 'err f-sb10');
      const long = () => utf8(input.value.trim()).length > L.C.webLabelMaxBytes;
      const say = () => {
        err.textContent = long() ? 'name too long' : '';
      };
      input.oninput = say;
      const ok = dlgButton('ok', async () => {
        const v = input.value.trim();
        if (!v || long()) {
          say();
          return;
        }
        try {
          const r = await app.request('DEV_NAME', { name: v });
          app.setName(r.name || v);
          close();
          this.redraw();
        } catch (e) {
          err.textContent = app.why(e);
        }
      });
      input.onkeydown = (e) => {
        if (e.key === 'Enter')
          ok.click();
      };
      add(box, el('div', 'head f-uc21', 'device name'), input, err,
        add(el('div', 'btns'), ok, dlgButton('cancel', close)));
      input.focus();
    });
  }

  async summary(dev) {
    const body = el('div', 'devbody');
    const hero = el('div', 'devhero');
    hero.appendChild(icon('device-hero', this.app.shell.look));
    const main = el('div', 'devmain');
    add(body, hero, main);
    dev.appendChild(body);
    const h = this.app.hello || {};
    const s = this.app.state || {};
    const data = el('div', 'data');
    const rows = [['Model', board(h.board)], ['Firmware', h.version || '']];
    if (s.battery !== undefined)
      rows.push(['Battery', battery(s)]);
    rows.push(['Address', location.hostname]);
    const cardOn = card.on(this.app);
    const both = card.both(this.app);
    const area = this.area();
    const totals = [['Card', ''], ['Internal storage', '']];
    if (cardOn)
      rows.splice(2, 0, ...(both ? totals : totals.slice(0, 1)));
    main.appendChild(data);
    this.progBox = el('div', 'devprog');
    main.appendChild(this.progBox);
    this.drawProg();
    const put = () => {
      clear(data);
      this.batt = null;
      const now = this.app.state || {};
      for (const [k, v] of rows) {
        const cell = el('div', 'v f-z9', k === 'Battery' && now.battery !== undefined ? battery(now) : v);
        if (k === 'Battery')
          this.batt = cell;
        add(data, el('div', 'k f-b9', k), cell);
      }
    };
    const total = (st, at) => {
      const fs = st.fs === 'vfat' ? 'FAT32' : st.fs === 'exfat' ? 'exFAT' : 'other';
      totals[Number(at)][1] = mib(st.totalMiB) + (at ? '' : ', ' + fs);
      put();
    };
    const show = (st) => {
      total(st, area);
      return this.gauge(st, area);
    };
    const lose = (at) => {
      rows.splice(rows.indexOf(totals[Number(at)]), 1);
      put();
    };
    if (!cardOn) {
      put();
      return;
    }
    const had = this.store[Number(area)];
    const slot = had ? show(had) : el('div', 'gauge wait');
    if (!had)
      put();
    main.insertBefore(slot, data);
    let st;
    const n = this.start();
    if (both) {
      main.insertBefore(this.roots(area), slot);
      if (this.store[Number(!area)])
        total(this.store[Number(!area)], !area);
      this.stored(!area).then((o) => {
        if (n !== this.seq)
          return;
        this.store[Number(!area)] = o;
        total(o, !area);
      }, () => {
        if (n === this.seq)
          lose(!area);
      });
    }
    try {
      st = await this.stored(area);
    } catch (e) {
      if (n !== this.seq || this.other(e))
        return;
      lose(area);
      main.replaceChild(el('div', 'err f-sb10', 'storage: ' + card.why(e, area)), slot);
      this.loaded();
      return;
    }
    if (n !== this.seq)
      return;
    this.store[Number(area)] = st;
    main.replaceChild(show(st), slot);
    this.loaded();
  }

  stored(area) {
    const at = Number(area);
    const all = this.storing;
    if (!all[at]) {
      const p = all[at] = card.storage(this.app, area).finally(() => {
        if (all[at] === p)
          all[at] = null;
      });
    }
    return all[at];
  }

  gauge(st, area) {
    const g = el('div', 'gauge');
    const bar = el('div', 'gbar');
    const read = el('div', 'gread');
    const l = el('span', 'f-b8');
    const total = Math.max(1, st.totalMiB || 0);
    const free = el('span', 'free f-z8' + ((st.freeMiB || 0) < LOW * total ? ' low' : ''), mib(st.freeMiB) + ' free');
    add(read, l, free);
    const parts = new Map((st.part || []).map((p) => [p.kind, p]));
    const segs = new Map();
    const focus = (k) => {
      for (const [n, s] of segs)
        s.classList.toggle('focus', n === k && n !== 'other');
      const p = segs.has(k) && parts.get(k);
      l.textContent = p ? (k === 'parts' ? 'unfinished uploads' : k) + ' ' + mib(p.mib) : '';
    };
    for (const k of KINDS) {
      const p = parts.get(k);
      if (!p || p.mib * GAUGE_W < total)
        continue;
      const s = el('div', 'gseg' + (k === 'other' ? ' other' : ''));
      s.style.width = (p.mib * 100) / total + '%';
      s.onmouseenter = () => focus(k);
      s.onclick = () => this.openKind(k, area);
      segs.set(k, s);
      bar.appendChild(s);
    }
    const u = this.app.uploads;
    const pend = u.batch && u.area() === area && ['running', 'paused', 'waiting'].includes(u.batch.state) ?
      u.left() / 1048576 : 0;
    if (pend * GAUGE_W >= total) {
      const s = el('div', 'gseg pred');
      s.style.width = (pend * 100) / total + '%';
      bar.appendChild(s);
    }
    const sheen = icon('gauge-sheen');
    sheen.setAttribute('preserveAspectRatio', 'none');
    sheen.classList.add('gsheen');
    const left = icon('gauge-left');
    left.classList.add('gleft');
    const right = icon('gauge-right');
    right.classList.add('gright');
    add(bar, sheen, left, right);
    const drawn = [...segs.keys()];
    const first = segs.has('music') ? 'music' : drawn.sort((a, b) => parts.get(b).mib - parts.get(a).mib)[0];
    bar.onmouseleave = () => focus(first);
    focus(first);
    add(g, bar, read);
    return g;
  }

  async openKind(k, area) {
    if (k === 'trash') {
      this.app.shell.go('device', this.route('trash', area));
      return;
    }
    let dir = root(area);
    if (k === 'music' || k === 'books') {
      let top;
      try {
        top = await card.list(this.app, dir);
      } catch (e) {
        this.app.fail(this.label(), { why: card.why(e, area) });
        return;
      }
      const names = k === 'music' ? ['music'] : ['audiobooks', 'audio books'];
      const hit = top.rows.find((r) => r.dir && !r.locked && names.includes(fold(r.name)));
      dir = hit ? join(dir, hit.name) : dir;
    }
    if (this.on())
      this.app.shell.go('device', this.route('card', area, dir));
  }

  sheet(cols, rows, opt = {}) {
    const wrap = el('div', 'sheet');
    if (opt.target)
      this.app.drag.target(wrap, opt.target);
    if (opt.empty && !rows.length) {
      const none = add(el('div', 'empty'), el('div', 'eh f-uc26', opt.empty));
      for (const [label, fn] of opt.acts || []) {
        const a = el('span', 'act f-sb14', label);
        a.tabIndex = 0;
        a.onclick = fn;
        a.onkeydown = (e) => {
          if (e.key === 'Enter' || e.key === ' ') {
            e.preventDefault();
            fn();
          }
        };
        none.appendChild(a);
      }
      wrap.appendChild(none);
      return wrap;
    }
    const inner = cols.reduce((a, c) => a + (c.fill ? FILL_MIN : c.w), 0) + 'px';
    const hdr = el('div', 'hdr f-caps8');
    const hin = el('div', 'hin');
    hin.style.minWidth = inner;
    for (const c of cols) {
      const h = el('div', 'c' + (c.fill ? ' fill' : '') + (c.num ? ' num' : ''), c.label || '');
      if (!c.fill)
        place(h, null, null, c.w);
      hin.appendChild(h);
    }
    hdr.appendChild(hin);
    const body = el('div', 'rows' + (opt.anim ? ' list-in' : ''));
    body.addEventListener('scroll', () => {
      hin.style.translate = -body.scrollLeft + 'px 0';
    });
    const line = (r, i) => {
      const row = el('div', 'row f-sb10' + (r.cls ? ' ' + r.cls : ''));
      row.dataset.fk = 'sheet\n' + i;
      row.style.minWidth = inner;
      for (const c of cols) {
        const cell = el('div', 'c' + (c.fill ? ' fill' : '') + (c.num ? ' num' : '') + (c.cls ? ' ' + c.cls : ''));
        if (c.bidi)
          cell.dir = 'auto';
        if (!c.fill)
          place(cell, null, null, c.w);
        const v = c.get(r.item, i);
        if (v && v.nodeType)
          cell.appendChild(v);
        else
          cell.textContent = v === undefined || v === null ? '' : String(v);
        row.appendChild(cell);
      }
      if (r.click)
        row.onclick = (e) => r.click(e, row);
      if (r.dbl)
        row.ondblclick = r.dbl;
      if (r.menu)
        row.oncontextmenu = (e) => this.app.menu.open(e, r.menu());
      if (r.drag) {
        row.draggable = true;
        row.addEventListener('dragstart', (e) => r.drag(e));
      }
      if (r.target)
        this.app.drag.target(row, r.target);
      if (r.reorder)
        this.app.drag.rows(row, r.reorder.list, i, r.reorder.label, r.reorder.move);
      return keyed(row);
    };
    if (opt.many)
      wrap.fill = (top, held, moved) => many(body, rows.length, (i) => line(opt.many(rows[i], i), i), top, held, moved);
    else
      rows.forEach((r, i) => body.appendChild(line(r, i)));
    add(wrap, hdr, body);
    scrollbar(wrap, body, { beside: 10, step: ROW, line: true });
    scrollbar(wrap, body, { beside: 1, step: ROW, across: true, line: true });
    return wrap;
  }

  async download(path) {
    try {
      const r = await this.app.request('CARD_GET', { path });
      const a = el('a');
      a.href = '/s/' + hex(r.stream);
      a.download = split(path)[1];
      a.click();
    } catch (e) {
      this.app.fail('download', { why: card.why(e, this.area()) });
    }
  }

  async files(dev, dir, entering) {
    if (dir !== this.selDir) {
      this.sel.clear();
      this.selDir = dir;
    }
    const app = this.app;
    const tb = el('div', 'toolbar');
    const files = this.chooser(false, (got) => this.upload(dir, got));
    const folder = this.chooser(true, (got) => this.upload(dir, got));
    const sel = () => [...this.sel].sort();
    const nf = button('new folder', () => this.ask('new folder', '', (v) =>
      this.named(dir, v) || this.one('mkdir', { path: [join(dir, v)] })));
    const rn = button('rename', () => {
      const n = sel()[0];
      if (!n)
        return;
      this.ask('rename', split(n)[1], (v) => this.named(dir, v) || this.one('rename', { path: [n], to: v }));
    });
    const dl = button('download', () => this.download(sel()[0]));
    const mv = button('move', () => this.pickDir(sel()));
    const tr = button('move to trash', () => this.toTrash(sel()));
    const sync = () => {
      const count = this.sel.size;
      rn.disabled = count !== 1;
      dl.disabled = count !== 1 || !((this.listing || {}).rows || []).some((r) => !r.dir && this.sel.has(join(dir, r.name)));
      mv.disabled = !count;
      tr.disabled = !count;
    };
    sync();
    add(tb, button('upload files', () => files.click()), button('upload folder', () => folder.click()), dl, nf, rn, mv, tr,
      files, folder);
    dev.appendChild(tb);
    const both = card.both(app);
    const area = this.area();
    const at = both ? rel(dir) : dir;
    const parts = at ? at.split('/') : [];
    const crumbs = both ? this.roots(area, parts.length > 0) : el('div', 'crumbs f-sb9');
    for (let i = both ? 1 : 0; i <= parts.length; i++) {
      const path = join(root(area), ...parts.slice(0, i));
      if (i)
        crumbs.appendChild(el('span', 'sep', '>'));
      const s = el('span', i === parts.length ? 'on' : 'go', i ? parts[i - 1] : 'card');
      if (i < parts.length) {
        s.onclick = () => this.cd(path);
        this.app.drag.target(s, this.dirTarget(path));
      }
      crumbs.appendChild(s);
    }
    dev.appendChild(crumbs);
    this.uqBox = el('div', 'uq');
    dev.appendChild(this.uqBox);
    this.uqKey = null;
    this.uq();
    const hold = el('div', 'sheetbox');
    dev.appendChild(hold);
    if (!this.store[Number(area)])
      this.stored(area).then((st) => {
        this.store[Number(area)] = st;
      }, () => {});
    let got;
    const n = this.start();
    try {
      got = await card.list(app, dir);
    } catch (e) {
      if (n !== this.seq || this.other(e))
        return;
      hold.appendChild(el('div', 'err f-sb10', this.label() + ': ' + card.why(e, area)));
      this.loaded();
      return;
    }
    if (n !== this.seq)
      return;
    if (!this.on() || this.sub(this.args()) !== 'card' || this.dir(this.args()) !== dir) {
      this.loaded();
      return;
    }
    this.listing = got;
    const live = new Set(got.rows.filter((r) => !r.locked).map((r) => join(dir, r.name)));
    for (const p of [...this.sel])
      if (!live.has(p))
        this.sel.delete(p);
    sync();
    const playing = app.view().track;
    const phone = themes.form() === 'phone';
    const cols = [
      { w: 29, cls: 'pick', get: (r) => {
        const c = el('span', 'check' + (this.sel.has(join(dir, r.name)) ? ' on' : '') + (r.locked ? ' off' : ''));
        const box = el('span', 'box');
        box.appendChild(icon('check'));
        c.appendChild(box);
        return c;
      } },
      { fill: true, label: 'name', bidi: true, cls: phone ? 'f-sb14' : undefined, get: (r) => r.name },
      phone ? null : { w: 140, label: 'type', get: (r) => (r.dir ? 'Folder' : type(r.name)) },
      { w: 85, num: true, label: 'size', get: (r) => (r.dir ? '' : card.size(r.size)) },
    ].filter(Boolean);
    hold.appendChild(this.sheet(cols, got.rows.map((r) => {
      const path = join(dir, r.name);
      return {
        item: r,
        cls: (this.sel.has(path) ? 'sel' : '') + (r.locked ? ' off locked' : '') +
          (r.track !== undefined && r.track === playing ? ' playing' : ''),
        click: (e, row) => {
          if (r.dir && !r.locked && e.type !== 'keydown' && !e.target.closest('.check')) {
            this.cd(path);
            return;
          }
          if (r.locked)
            return;
          if (this.sel.has(path))
            this.sel.delete(path);
          else
            this.sel.add(path);
          const on = this.sel.has(path);
          row.classList.toggle('sel', on);
          for (const c of row.querySelectorAll('.check'))
            c.classList.toggle('on', on);
          sync();
        },
        dbl: r.dir && !r.locked ? (e) => {
          if (!e.target.closest('.check'))
            this.cd(path);
        } : r.track !== undefined ? (e) => {
          if (!e.target.closest('.check'))
            this.playFile(got.rows, r);
        } : null,
        menu: r.locked ? null : () => [
          r.dir ? ['Open', () => this.cd(path)] : ['Download', () => this.download(path)],
          ['Rename', () => this.ask('rename', r.name, (v) => this.named(dir, v) || this.one('rename', { path: [path], to: v }))],
          ['Move to', () => this.pickDir([path])],
          ['Move to trash', () => this.toTrash([path])],
        ],
        drag: r.locked ? null : (e) => {
          const list = this.sel.has(path) ? sel() : [path];
          app.drag.begin(e, { kind: 'files', paths: list }, list.length === 1 ? r.name : list.length + ' items');
        },
        target: r.dir && !r.locked ? this.dirTarget(path) : null,
      };
    }), { anim: entering, target: this.dirTarget(dir, true), empty: 'this folder is empty',
      acts: [['upload files', () => files.click()], ['upload folder', () => folder.click()]] }));
    this.kept(hold);
    this.loaded();
  }

  fs(area) {
    const st = this.store[Number(area)];
    return st ? st.fs : '';
  }

  playFile(rows, r) {
    const list = rows.filter((x) => !x.dir && x.track !== undefined).map((x) => ({ first: x.track, name: x.name }));
    this.app.music.playTracks(list.map((x) => x.first), list.findIndex((x) => x.first === r.track), list);
  }

  named(dir, v) {
    const area = internal(dir);
    const vfat = this.fs(area) === 'vfat';
    return card.word(nameWhy(v, vfat) || pathWhy(join(dir, v), vfat), area);
  }

  async one(kind, body) {
    if (this.busy)
      return this.running();
    this.drop();
    try {
      await card.op(this.app, kind, body, this.listing && this.listing.rev);
    } catch (e) {
      if (e.code === L.E.busy && e.why === 'playing') {
        this.refusedPlaying = true;
        this.drawWork();
        return PLAYS;
      }
      if (e.code === L.E.staleRev)
        this.refresh('card');
      return card.why(e, internal(body.path[0]));
    }
    if (kind === 'rename')
      this.waits(internal(body.path[0]));
    this.drawWork();
    return '';
  }

  chooser(folder, fn) {
    const input = el('input');
    input.type = 'file';
    input.multiple = true;
    input.hidden = true;
    input.webkitdirectory = folder;
    input.onchange = () => {
      let got;
      try {
        got = picked(input.files);
      } catch (e) {
        input.value = '';
        this.app.fail('upload', { why: e.message });
        return;
      }
      input.value = '';
      fn(got);
    };
    return input;
  }

  upnote() {
    this.noteBox = el('div', 'upnote f-z9');
    this.noteKey = null;
    this.drawNote();
    return this.noteBox;
  }

  drawNote() {
    const box = this.noteBox;
    const u = this.app.uploads;
    const t = u.totals();
    const key = u.busy() + ':' + t.done + ':' + t.files + ':' + card.on(this.app);
    if (key === this.noteKey)
      return;
    this.noteKey = key;
    clear(box);
    if (u.busy()) {
      add(box, el('span', '', t.done + ' of ' + t.files + ' files uploaded.'),
        link('show uploads', () => this.app.shell.go('device', this.route('card', u.area(), u.batch.target))));
      return;
    }
    if (!card.on(this.app))
      return;
    const files = this.chooser(false, (got) => this.toMusic(got));
    const folder = this.chooser(true, (got) => this.toMusic(got));
    add(box, link('upload files', () => files.click()), link('upload folder', () => folder.click()), files, folder);
  }

  cd(path) {
    this.sel.clear();
    this.app.shell.go('device', this.route('card', internal(path), path));
  }

  dirTarget(dir, area) {
    return {
      area,
      accept: (c) => c.ext || (c.drag && c.drag.kind === 'files' &&
        c.drag.paths.every((p) => internal(p) === internal(dir) && p !== dir && !dir.startsWith(p + '/') &&
          split(p)[0] !== dir)),
      drop: (c) => {
        if (c.ext)
          this.dropped(c.e.dataTransfer, dir);
        else
          this.move(c.drag.paths, dir);
      },
    };
  }

  dropped(dt, dir) {
    const es = entries(dt);
    if (!es) {
      this.info('upload', ['drop is not supported in this browser: use upload folder']);
      return;
    }
    walk(es).then((got) => this.upload(dir, got), (e) => this.tooMany(e));
  }

  tooMany(e) {
    const why = e instanceof TooMany ? 'over 10000 files and folders in one drop' : e.message;
    this.app.fail('upload', { why });
  }

  async dropMusic(dt) {
    const es = entries(dt);
    if (!es) {
      this.dropped(dt, '');
      return;
    }
    let got;
    try {
      got = await walk(es);
    } catch (e) {
      this.tooMany(e);
      return;
    }
    this.toMusic(got);
  }

  async toMusic(got) {
    const area = this.area();
    let top;
    try {
      top = await card.list(this.app, root(area));
    } catch (e) {
      this.app.fail('upload', { why: card.why(e, area) });
      return;
    }
    const m = musicDir(top.rows);
    this.upload(join(root(area), m.name), got, m.make);
  }

  async upload(dir, got, make) {
    const app = this.app;
    if (!card.on(app)) {
      app.fail('upload', { why: 'card files are not available on this device' });
      return;
    }
    if (app.uploads.rematch(got, dir))
      return;
    if (app.uploads.busy()) {
      app.fail('upload', { why: 'an upload is running: wait for it, or cancel it' });
      return;
    }
    const area = internal(dir);
    let st;
    try {
      st = this.store[Number(area)] = await this.stored(area);
    } catch (e) {
      app.fail('upload', { why: card.why(e, area) });
      return;
    }
    let r;
    try {
      r = await plan(got, dir, {
        fs: st.fs,
        list: async (p) => {
          if (make && p === dir)
            return [];
          try {
            return (await card.list(app, p)).rows;
          } catch (e) {
            if (e.code === L.E.notFound)
              return [];
            throw e;
          }
        },
        ask: (f, to) => this.clash(f, to),
      });
    } catch (e) {
      app.fail('upload', { why: card.why(e, area) });
      return;
    }
    for (const s of r.skipped)
      s.why = card.word(s.why, area);
    if (!r.files.length && !r.mkdir.length) {
      this.note('nothing to upload' + (r.skipped.length ? ': ' + r.skipped.length + ' skipped' : ''));
      return;
    }
    if (make)
      r.mkdir.unshift(dir);
    const bytes = r.files.reduce((a, f) => a + f.size, 0);
    let p;
    try {
      p = await card.plan(app, dir, bytes, r.files.length, r.mkdir.length);
    } catch (e) {
      app.fail('upload', { why: card.why(e, area) });
      return;
    }
    if (!p.ok) {
      const lines = [];
      const trash = (st.part || []).find((x) => x.kind === 'trash');
      if (p.shortfall)
        lines.push((area ? 'Internal storage' : 'The card') + ' needs ' + card.size(p.shortfall) +
          ' more. The trash holds ' + mib(trash ? trash.mib : 0) +
          '. Empty it on the device: Settings > connect > WEB UI > TRASH.');
      if (p.dataShortfall)
        lines.push('The device needs ' + card.size(p.dataShortfall) + ' more room for its library files.');
      this.info('not enough space', lines.length ? lines : ['The device refused the upload.']);
      return;
    }
    r.card = { total: st.totalMiB || 0, free: st.freeMiB || 0 };
    r.vfat = st.fs === 'vfat';
    if (!app.uploads.start(dir, r))
      app.fail('upload', { why: 'an upload is running: wait for it, or cancel it' });
  }

  clash(f, to) {
    return new Promise((resolve, reject) => {
      let all = false;
      const gone = () => {
        if (this.clashGone === gone)
          this.clashGone = null;
        reject(new Error('cancelled'));
      };
      this.clashGone = gone;
      this.app.shell.dialog((box, close) => {
        box.classList.add('msg');
        const pick = (act) => {
          this.clashGone = null;
          close();
          resolve({ act, all });
        };
        const apply = el('span', 'check f-sb10');
        apply.tabIndex = 0;
        const ab = el('span', 'box');
        ab.appendChild(icon('check'));
        add(apply, ab, document.createTextNode('apply to all'));
        apply.onclick = () => {
          all = !all;
          apply.classList.toggle('on', all);
        };
        const at = el('div', 'txt f-sb10', rel(to));
        at.dir = 'auto';
        add(box, el('div', 'head f-uc21', 'file exists'), at,
          el('div', 'note f-sb8', 'The new file is ' + card.size(f.size) +
            '. Replace moves the one on ' + (internal(to) ? ROOTS[1] : 'the card') + ' to the trash.'), apply,
          add(el('div', 'btns'), dlgButton('replace', () => pick('replace')),
            dlgButton('keep both', () => pick('keep')), dlgButton('skip', () => pick('skip'))));
      }, gone);
    });
  }

  info(head, lines, rest) {
    this.app.shell.dialog((box, close) => {
      box.classList.add('msg');
      box.appendChild(el('div', 'head f-uc21', head));
      for (const l of lines)
        box.appendChild(el('div', 'txt f-sb10', l));
      const list = rest && rest.length ? el('div', 'props') : null;
      if (list) {
        for (const l of rest) {
          const t = el('div', 'txt f-sb10', l);
          t.dir = 'auto';
          list.appendChild(t);
        }
        box.appendChild(list);
      }
      const ok = dlgButton('ok', close);
      ok.classList.add('dflt');
      box.appendChild(add(el('div', 'btns'), ok));
      if (list)
        scrollbar(box, list, { beside: 0, step: PATH_ROW });
      ok.focus();
    });
  }

  note(text) {
    this.app.shell.say('upload', text);
    clearTimeout(this.noteT);
    this.noteT = setTimeout(() => this.app.shell.say('upload', ''), 10000);
  }

  waits(area) {
    if (area && DOWN.includes((this.app.state || {}).card))
      this.note('card playlists will update when the card is back');
  }

  ask(head, value, fn) {
    this.app.shell.dialog((box, close) => {
      const input = el('input', 'edit');
      input.value = value;
      const err = el('div', 'err f-sb10');
      const ok = dlgButton('ok', async () => {
        const v = input.value.trim();
        if (!v || ok.disabled)
          return;
        let why;
        ok.disabled = true;
        try {
          why = await fn(v);
        } catch (e) {
          why = card.why(e);
        }
        ok.disabled = false;
        if (why) {
          err.textContent = why;
          return;
        }
        close();
        this.sel.clear();
        this.redraw();
      });
      input.onkeydown = (e) => {
        if (e.key === 'Enter')
          ok.click();
      };
      add(box, el('div', 'head f-uc21', head), input, err, add(el('div', 'btns'), ok, dlgButton('cancel', close)));
      input.focus();
    });
  }

  async pickDir(paths) {
    const app = this.app;
    const moving = new Set(paths);
    const area = internal(paths[0]);
    const top = root(area);
    let dir = top;
    let got;
    try {
      got = await card.list(app, dir);
    } catch (e) {
      app.fail('move', { why: card.why(e, area) });
      return;
    }
    if (!this.on())
      return;
    app.shell.dialog((box, close) => {
      const at = el('div', 'txt f-sb10');
      at.dir = 'auto';
      const list = el('div', 'picks');
      const here = dlgButton('move here', () => {
        close();
        this.move(paths, dir);
      });
      const no = dlgButton('cancel', close);
      no.classList.add('dflt');
      let seq = 0;
      const go = async (to) => {
        const n = ++seq;
        let next;
        try {
          next = await card.list(app, to);
        } catch (e) {
          app.fail('move', { why: card.why(e, area) });
          return;
        }
        if (n !== seq)
          return;
        dir = to;
        fill(next.rows);
      };
      const pick = (name, to) => {
        const b = el('button', 'pick f-sb10', name);
        b.dir = 'auto';
        b.onclick = () => go(to);
        list.appendChild(b);
      };
      const fill = (rows) => {
        at.textContent = rel(dir) || ROOTS[Number(area)];
        clear(list);
        if (dir !== top)
          pick('..', split(dir)[0]);
        for (const r of rows)
          if (r.dir && !r.locked && !moving.has(join(dir, r.name)))
            pick(r.name, join(dir, r.name));
        here.disabled = paths.every((p) => split(p)[0] === dir);
        list.scrollTop = 0;
      };
      fill(got.rows);
      add(box, el('div', 'head f-uc21', 'move to'), at, list, add(el('div', 'btns'), here, no));
      scrollbar(box, list, { beside: 0, step: PICK_ROW });
      no.focus();
    });
  }

  async move(paths, dir) {
    if (locked(rel(dir) ? rel(dir).split('/') : [])) {
      this.app.fail('move', { why: 'a folder the device keeps for itself' });
      return;
    }
    const deep = paths.map((p) => depthWhy(join(dir, split(p)[1]))).find(Boolean);
    if (deep) {
      this.app.fail('move', { why: deep });
      return;
    }
    await this.cardOp('move', 'move', { to: dir }, paths, this.listing && this.listing.rev);
  }

  toTrash(paths) {
    return this.cardOp('move to trash', 'trash', {}, paths, this.listing && this.listing.rev);
  }

  running() {
    return card.both(this.app) ? 'another change is running' : 'another card change is running';
  }

  async cardOp(what, kind, base, paths, rev, from = 0) {
    const area = internal(paths[0] || '');
    const deep = paths.map(depthWhy).find(Boolean);
    if (deep) {
      this.app.fail(what, { why: deep });
      return;
    }
    if (this.busy) {
      this.app.fail(what, { why: this.running() });
      return;
    }
    this.busy = true;
    this.drop();
    try {
      const r = await card.ops(this.app, kind, base, 'path', paths, rev, undefined,
        this.counter('moving', kind === 'trash' ? ' to trash' : '', from));
      this.opDone(what, r, area, base.to);
      if (kind === 'move' && r.done)
        this.waits(area);
    } catch (e) {
      if (e.all)
        this.opDone(what, e.all, area, base.to);
      if (kind === 'move' && e.all && e.all.done)
        this.waits(area);
      const playing = e.code === L.E.busy && e.why === 'playing';
      if (playing && this.on())
        this.held = {
          what, kind, base, paths: e.rest.list, rev: e.rest.rev, from: from + paths.length - e.rest.list.length,
        };
      else
        this.app.fail(what, { why: playing ? PLAYS : card.why(e, area) });
    }
    this.busy = false;
    this.again = false;
    this.count = '';
    this.sel.clear();
    this.drawWork();
    this.redraw();
  }

  counter(doing, tail, from) {
    return (n, of) => {
      this.count = doing + ' ' + (from + n) + ' of ' + (from + of) + tail;
      this.drawWork();
    };
  }

  drawWork() {
    const box = this.workBox;
    if (!box)
      return;
    clear(box);
    if (this.count)
      box.appendChild(el('span', 'note f-z9', this.count));
    const st = this.app.state || {};
    const b = this.app.uploads.batch;
    const tp = (cmd, what) => () => this.app.request('TRANSPORT', { cmd }).catch((e) => this.app.fail(what, e));
    const waits = this.held || (b && b.state === 'waiting' && b.word === 'playing');
    if ((waits || this.refusedPlaying) && st.playing)
      add(box, el('span', 'note f-z9', waits ? PLAYING : PLAYS), button('pause device', tp('pause', 'pause device')));
    box.hidden = !box.firstChild;
  }

  opDone(what, r, area, to) {
    if (!r || !r.failed)
      return;
    const why = r.failedWhy || [];
    const word = (p, w) => (w === 'intoSelf' && to !== undefined && split(p)[0] === to ? 'already in this folder'
      : card.word(WHY[w], area));
    const paths = (r.failedPath || []).map((p, i) => (word(p, why[i]) ? rel(p) + ': ' + word(p, why[i]) : rel(p)));
    this.info(what, [r.failed + (r.failed === 1 ? ' item' : ' items') + ' not done.'], paths);
  }

  async trash(dev, entering) {
    let rows = [];
    const tb = el('div', 'toolbar');
    const rs = button('restore', () => this.restore(rows.filter((r) => this.tsel.has(r.id)), area));
    const all = button('restore all', () => this.restore(rows.filter((r) => r.path), area));
    const sync = () => {
      rs.disabled = !this.tsel.size;
    };
    rs.disabled = true;
    all.disabled = true;
    add(tb, rs, all);
    dev.appendChild(tb);
    const area = this.area();
    if (card.both(this.app))
      dev.appendChild(this.roots(area));
    const hold = el('div', 'sheetbox');
    dev.appendChild(hold);
    let t;
    const n = this.start();
    try {
      t = await card.trash(this.app, area);
    } catch (e) {
      if (n !== this.seq || this.other(e))
        return;
      hold.appendChild(el('div', 'err f-sb10', 'trash: ' + card.why(e, area)));
      this.loaded();
      return;
    }
    if (n !== this.seq)
      return;
    if (!this.on() || this.sub(this.args()) !== 'trash') {
      this.loaded();
      return;
    }
    rows = t.rows;
    for (const id of this.tsel)
      if (!rows.some((r) => r.id === id && r.path))
        this.tsel.delete(id);
    sync();
    all.disabled = !rows.some((r) => r.path);
    const files = rows.reduce((a, r) => a + (r.files || (r.dir ? 0 : 1)), 0);
    const bytes = rows.reduce((a, r) => a + Number(r.size || 0), 0);
    hold.appendChild(el('div', 'note f-sb10', files + (files === 1 ? ' file, ' : ' files, ') + card.size(bytes) +
      ' in the trash. Empty it on the device: Settings > connect > WEB UI > TRASH.'));
    const cols = [
      { w: 29, cls: 'pick', get: (r) => {
        const c = el('span', 'check' + (this.tsel.has(r.id) ? ' on' : '') + (r.path ? '' : ' off'));
        const box = el('span', 'box');
        box.appendChild(icon('check'));
        c.appendChild(box);
        return c;
      } },
      { fill: true, label: 'original path', bidi: true, cls: themes.form() === 'phone' ? 'f-sb14' : undefined,
        get: (r) => (r.path ? rel(r.path) : 'unknown') },
      { w: 55, num: true, label: 'files', get: (r) => r.files || '' },
      { w: 85, num: true, label: 'size', get: (r) => card.size(r.size) },
      { w: 85, get: (r) => (r.path ? button('restore', () => this.restore([r], area)) : '') },
    ];
    hold.appendChild(this.sheet(cols, rows.map((r) => ({
      item: r,
      cls: (this.tsel.has(r.id) ? 'sel' : '') + (r.path ? '' : ' off locked'),
      click: r.path ? (e, row) => {
        if (e.target.closest('.btn'))
          return;
        if (this.tsel.has(r.id))
          this.tsel.delete(r.id);
        else
          this.tsel.add(r.id);
        const on = this.tsel.has(r.id);
        row.classList.toggle('sel', on);
        for (const c of row.querySelectorAll('.check'))
          c.classList.toggle('on', on);
        sync();
      } : null,
    })), { anim: entering, empty: 'the trash is empty' }));
    this.kept(hold);
    this.loaded();
  }

  async restore(rows, area) {
    if (!rows.length)
      return;
    if (this.busy) {
      this.app.fail('restore', { why: this.running() });
      return;
    }
    this.busy = true;
    this.drop();
    let playing = false;
    try {
      this.restored(rows, await card.ops(this.app, 'restore', card.own(area), 'trash', rows.map((r) => r.id), undefined,
        undefined, this.counter('restoring', '', 0)), area);
    } catch (e) {
      if (e.all)
        this.restored(rows, e.all, area);
      playing = e.code === L.E.busy && e.why === 'playing';
      if (playing && this.on())
        this.refusedPlaying = true;
      else
        this.app.fail('restore', { why: playing ? PLAYS : card.why(e, area) });
    }
    this.busy = false;
    this.again = false;
    this.count = '';
    if (!playing)
      this.tsel.clear();
    this.redraw();
  }

  restored(rows, rep, area) {
    if (!rep.failed)
      return;
    if (rows.length > 1) {
      this.opDone('restore', rep, area);
      return;
    }
    const r = rows[0];
    const why = (rep.failedWhy || [])[0] || 'exists';
    const p = (rep.failedPath || [])[0];
    const path = p && p !== String(r.id) ? p : r.path;
    this.info('restore', [rel(path) + ': ' + (card.word(WHY[why], area) || 'not restored') +
      '. The item stays in the trash.']);
  }

  queue(dev, entering) {
    const p = this.app.player;
    const m = this.app.music;
    const tb = el('div', 'toolbar');
    const off = p.queue.filter((r) => m.off(r)).length;
    const play = button('play', () => {
      m.playQueue(p.at);
      this.app.nowPlaying();
    });
    play.disabled = !p.queue.length || !!this.app.flipping;
    const empty = button('clear', () => {
      if (!m.held('clear'))
        p.clear();
    });
    empty.disabled = !p.queue.length;
    const mins = typeof p.sleep === 'number' && !SLEEPS.includes(p.sleep) ? [...SLEEPS, p.sleep].sort((a, b) => a - b) :
      SLEEPS;
    const sleeps = [[null, 'bedtime timer off'], ...mins.map((n) => [n, 'bedtime timer ' + n + ' min']),
      ['track', 'bedtime timer end of track']];
    const at = Math.max(0, sleeps.findIndex(([v]) => v === p.sleep));
    const sleep = el('button', 'combo f-sb10', sleeps[at][1]);
    sleep.setAttribute('aria-haspopup', 'menu');
    sleep.onclick = () => {
      const r = sleep.getBoundingClientRect();
      this.app.menu.open({ clientX: r.left, clientY: r.bottom, preventDefault: () => {} },
        sleeps.map(([v, label]) => [label, () => p.setSleep(v)]), { minWidth: sleep.offsetWidth, current: at });
    };
    sleep.onkeydown = (e) => {
      if (e.key === 'ArrowDown') {
        e.preventDefault();
        sleep.onclick();
      }
    };
    const note = off ? el('span', 'note f-z9', off + ' of ' + p.queue.length + ' songs not playable in this browser') : null;
    add(tb, play, empty, sleep, note);
    dev.appendChild(tb);
    const cols = themes.form() === 'phone' ? [
      { fill: true, label: 'song', get: (r) => pair(r.name, m.off(r) ? r.why || 'not playable here' : r.artist || '') },
    ] : [
      { w: 55, num: true, label: '#', get: (r, i) => i + 1 },
      { w: 180, label: 'song', bidi: true, get: (r) => r.name },
      { w: 130, label: 'artist', bidi: true, get: (r) => r.artist || '' },
      { w: 130, label: 'album', bidi: true, get: (r) => r.album || '' },
      { w: 55, num: true, label: 'time', get: (r) => (r.durationMs ? clock(r.durationMs) : '') },
      { fill: true, label: 'format', cls: 'why', get: (r) => {
        const n = codec.name(r.codec);
        return m.off(r) ? (n ? n + ', ' : '') + (r.why || 'not playable here') : n;
      } },
    ];
    const rows = p.queue;
    const now = (i) => p.queue.indexOf(rows[i]);
    const move = (i, j) => {
      if (m.held('move'))
        return;
      this.qsel = rows[i];
      p.move(now(i), now(j));
    };
    const line = (r, i) => ({
      item: r,
      cls: (m.off(r) ? 'off' : '') + (p.active() && i === p.at ? ' playing' : '') + (r === this.qsel ? ' sel' : ''),
      click: () => {
        this.qsel = r;
        this.refresh('queue');
      },
      reorder: { list: 'queue', label: r.name, move },
      dbl: m.off(r) ? null : () => m.playQueue(now(i)),
      menu: () => [
        ['Play', m.off(r) ? null : () => m.playQueue(now(i))],
        ['Move up', i > 0 ? () => move(i, i - 1) : null],
        ['Move down', i + 1 < p.queue.length ? () => move(i, i + 1) : null],
        ['Remove', () => {
          this.qsel = undefined;
          if (!m.held('remove'))
            p.remove(now(i));
        }],
      ],
    });
    const sheet = this.sheet(cols, p.queue, { many: line, anim: entering, empty: 'you have no songs in the browser queue',
      acts: [['play songs from the collection', () => this.app.shell.go('collection')]] });
    dev.appendChild(sheet);
    const drag = this.app.drag;
    if (sheet.fill)
      sheet.fill(this.keepTop || 0, (i) => !!drag.cur && drag.cur.list === 'queue' && drag.cur.from === i,
        entering || this.front === undefined ? 0 : p.front - this.front);
    this.front = p.front;
    this.keepTop = 0;
  }

  nudge(d) {
    const p = this.app.player;
    if (!this.on() || this.sub(this.args()) !== 'queue' || this.qsel === undefined)
      return;
    const i = p.queue.indexOf(this.qsel);
    const j = i + d;
    if (i < 0 || j < 0 || j >= p.queue.length)
      return;
    p.move(i, j);
  }

  uqSoon() {
    const now = Date.now();
    if (now - this.uqAt >= 250) {
      clearTimeout(this.uqT);
      this.uqT = 0;
      this.uq();
      return;
    }
    if (!this.uqT)
      this.uqT = setTimeout(() => {
        this.uqT = 0;
        this.uq();
      }, 250 - (now - this.uqAt));
  }

  drawProg() {
    const box = this.progBox;
    if (!box || !box.isConnected)
      return;
    clearTimeout(this.progT);
    const u = this.app.uploads;
    const b = u.batch;
    const end = !!b && (b.state === 'done' || b.state === 'cancelled');
    const left = end ? PROG_MS - (Date.now() - (b.endAt || 0)) : 0;
    clear(box);
    box.hidden = !b || (end && left <= 0);
    if (box.hidden)
      return;
    if (end)
      this.progT = setTimeout(() => this.drawProg(), left);
    const t = u.totals();
    const pct = Math.floor((t.got * 100) / Math.max(1, t.bytes));
    const msg = b.state === 'done' ? 'upload done' : b.state === 'cancelled' ? 'upload cancelled' :
      b.state === 'running' ? 'uploading' : b.why || 'upload paused';
    add(box, el('div', 'tt f-b12', end || pct >= 100 ? msg : pct + '% ' + msg), el('div', 'f-z12', u.sum(t)));
  }

  uq() {
    this.uqAt = Date.now();
    clearTimeout(this.uqTick);
    this.drawWork();
    this.drawProg();
    const box = this.uqBox;
    if (!box || !box.isConnected)
      return;
    const u = this.app.uploads;
    const b = u.batch;
    if (!b) {
      clear(box);
      this.uqKey = null;
      box.hidden = true;
      return;
    }
    box.hidden = false;
    if (b.state === 'running')
      this.uqTick = setTimeout(() => this.uqSoon(), 1000);
    const t = u.totals();
    const rate = u.rate();
    let say = u.sum(t);
    if (t.skipped)
      say += ', ' + t.skipped + ' skipped';
    if (b.state === 'running' && rate)
      say += ', ' + card.size(rate) + '/s';
    const key = [b.state, b.why, b.kept, b.left, b.dirsLeft, b.pausing, b.skipped.length, b.files.length,
      b.files.map((f) => f.state + this.word(f, b) + f.to).join('\n')].join('|');
    if (key === this.uqKey && this.uqRows && this.uqBatch === b) {
      this.uqSay.textContent = say;
      for (const f of b.files)
        if (f.state === 'active')
          this.progress(f);
      return;
    }
    this.uqKey = key;
    this.uqBatch = b;
    this.uqRows = new Map();
    clear(box);
    const head = el('div', 'uqhead');
    this.uqSay = el('span', 'f-sb9', say);
    add(head, this.uqSay, el('span', 'sp'));
    if (b.state === 'running' && !b.pausing)
      head.appendChild(link('pause', () => u.pause()));
    if (b.state === 'paused' || (b.state === 'waiting' && b.word !== 'playing' && b.word !== 'mtp'))
      head.appendChild(link('resume', () => u.resume()));
    if (u.busy())
      head.appendChild(link('cancel', () => u.cancel()));
    else
      head.appendChild(link('clear', () => u.clear()));
    box.appendChild(head);
    if (b.why)
      box.appendChild(el('div', 'note f-z9' + (b.state === 'paused' ? ' err' : ''), b.why));
    if (!b.kept)
      box.appendChild(el('div', 'note f-z9', 'this upload stops if the page reloads'));
    const where = u.area() ? ROOTS[1] : 'the card';
    if (b.left)
      box.appendChild(el('div', 'note f-z9', b.left === 1 ?
        '1 unfinished upload stays on ' + where + ' until the device clears it' :
        b.left + ' unfinished uploads stay on ' + where + ' until the device clears them'));
    if (b.dirsLeft)
      box.appendChild(el('div', 'note f-z9', b.dirsLeft === 1 ? '1 new folder stays on ' + where :
        b.dirsLeft + ' new folders stay on ' + where));
    const rows = el('div', 'uqrows');
    const [big, small] = themes.form() === 'phone' ? ['f-sb14', 'f-caps8'] : ['f-sb10', 'f-z9'];
    for (const f of b.files) {
      const r = el('div', 'uqrow' + (f.state === 'cancelled' ? ' off' : ''));
      const pr = el('div', 'prog');
      const bar = el('div', 'bar');
      pr.appendChild(bar);
      const acts = el('span', 'acts');
      if (f.state === 'queued' || (f.state === 'active' && !f.ended))
        acts.appendChild(link('cancel', () => u.cancel(f)));
      else if (f.state === 'failed' && f.file)
        acts.appendChild(link('retry', () => u.retry(f)));
      const sz = el('span', 'sz ' + small);
      const what = this.word(f, b);
      const nm = el('span', 'nm ' + big, rel(f.to));
      nm.dir = 'auto';
      const st = el('span', 'st ' + small + (f.state === 'failed' ? ' err' : ''), what);
      st.title = what;
      add(r, pr, nm, sz, st, acts);
      this.uqRows.set(f, { bar, sz });
      this.progress(f);
      rows.appendChild(r);
    }
    for (const s of b.skipped) {
      const r = el('div', 'uqrow off');
      const nm = el('span', 'nm ' + big, s.path);
      nm.dir = 'auto';
      const st = el('span', 'st ' + small, s.why ? 'skipped, ' + s.why : 'skipped');
      st.title = st.textContent;
      add(r, el('span', 'pspace'), nm, el('span', 'sz ' + small, ''), st, el('span', 'acts'));
      rows.appendChild(r);
    }
    box.appendChild(rows);
    scrollbar(box, rows, { beside: 10, step: ROW });
  }

  word(f, b) {
    if (f.state === 'failed')
      return f.why ? 'failed, ' + f.why : 'failed';
    if (f.state === 'active')
      return f.held ? 'waiting' : f.ended ? 'checking' :
        (f.miss >= 0 && f.miss === f.good) || f.restarted ? 'sending again' : STATES.active;
    if (f.state === 'queued' && f.got > 0 && b.state !== 'running')
      return b.state === 'waiting' ? 'waiting' : 'paused';
    return STATES[f.state] || f.state;
  }

  progress(f) {
    const r = this.uqRows && this.uqRows.get(f);
    if (!r)
      return;
    const got = f.state === 'done' ? f.size : f.got || 0;
    place(r.bar, null, null, Math.min(f.state === 'done' ? 97 : 96, Math.round((got / Math.max(1, f.size)) * 97)));
    r.sz.textContent = card.size(got) + ' of ' + card.size(f.size);
  }
}

