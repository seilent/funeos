import * as L from '../link.js';
import { el, add, clear, place, icon, noart } from './dom.js';
import { ROW, TALL, head, divider, vlist, keyed, pair } from './list.js';
import * as themes from './themes.js';
import { Pages } from '../lib.js';
import { clock } from './transport.js';
import * as card from '../card.js';
import { FAVORITES, HEARTS } from '../music.js';

const VIEWS = [['artists', 'artists'], ['genres', 'genres'], ['albums', 'albums'], ['songs', 'songs'],
  ['playlists', 'playlists'], ['folders', 'folders']];
const Y0 = 192;
const BOTTOM = 115;
const PHONE_BOTTOM = 179;
const TABLE_BOTTOM = 145;
const BASE_W = 1012;
const ROOM = 42;
const SONGS_W = 851;
const PL_W = 530;
const AIR_HEADS = [['station', 57], ['song', 305], ['address', 505]];
const AIR_X = 474;
const AIR_END = 57;
const PL_HEADS = [['#', 28], ['song', 91], ['artist', 243], ['album', 348], ['time', 458]];
const PL_LINES = [77, 229, 334, 444, 504, 529];
const NAME_W = 230;
const NAME_MIN = 139;
const ICONS_MIN = 204;
const HBAR = 12;
const HEAD_ROW = 31;
const RING = 9;
const FAV_LIST = ':favorites';
const LIST_GAP = 9;
const CAPTION = 40;
const TIME_W = 56;
const SPOT_MS = 700;
const ABOVE = 3;
const GRID_GAP = 6;
const LAST = { genre: 'genre', length: 'length', albumArtist: 'album artist' };
const LETTERS = ['#', ...'abcdefghijklmnopqrstuvwxyz', '\u3042', '\u304b', '\u3055', '\u305f', '\u306a', '\u306f', '\u307e',
  '\u3084', '\u3089', '\u308f', '\u6f22'];
let W = BASE_W;
let D = 0;
let S1 = 0;
let S2 = 0;
let P = [57, 280, 658];
let SIDE = 0;
let Y1 = 578;
let H = Y1 - Y0;
let TY1 = 548;
let PHONE = false;
const ROOT = { artist: null, genre: null, album: null, pl: null, folder: null };

class Feed {
  constructor(page, view, parent, group) {
    this.page = page;
    this.view = view;
    this.parent = parent || '';
    this.group = group || null;
    this.sel = null;
    this.list = null;
    this.ears = [];
    this.items = [];
    this.make();
  }

  make() {
    this.moving = undefined;
    if (this.p)
      this.p.drop();
    const p = new Pages(this.page.app, this.view, this.parent);
    this.p = p;
    this.snap = this.page.music.snap;
    this.told = false;
    this.ready = false;
    p.on(() => this.update());
    if (this.group)
      p.all().then(() => {
        if (p === this.p && !p.stale) {
          this.items = this.group(p.rows);
          this.ready = true;
          this.update();
        }
      });
    else
      p.start();
  }

  count() {
    return (this.group ? this.items.length : this.p.total || 0) + (this.extra || 0);
  }

  item(k) {
    return this.group ? this.items[k] : { r: this.p.get(k), i: k };
  }

  row(k) {
    const it = this.item(k);
    return it ? it.r : undefined;
  }

  total() {
    return this.p.total;
  }

  update() {
    if (this.p.stale) {
      this.page.stale(this);
      return;
    }
    for (const fn of this.ears)
      fn();
    const e = this.p.error;
    if (e && !this.told && e.code !== this.quiet) {
      this.told = true;
      this.page.app.fail('library', e);
    }
    if (this.list)
      this.list.resize(this.count());
    this.seat();
  }

  seat() {
    if (!this.want || !this.list || !this.count())
      return;
    this.list.scrollTop = this.want;
    this.want = 0;
  }

  drop() {
    this.p.drop();
  }
}

function rowCls() {
  return PHONE ? 'lrow f-sb14' : 'lrow f-sb10';
}

function bidi(tag, cls, text) {
  const n = el(tag, cls, text);
  n.dir = 'auto';
  return n;
}

function flat(rows) {
  const out = [];
  rows.forEach((r, i) => {
    if (r)
      out.push({ r, i });
  });
  return out;
}

function numbered(items) {
  let start = 0;
  for (let k = 0; k <= items.length; k++) {
    if (k === items.length || items[k].h !== undefined) {
      const part = items.slice(start, k).filter((it) => it.r);
      const num = part.some((it) => it.r.trackNo !== undefined);
      for (const it of part)
        it.num = num;
      start = k + 1;
    }
  }
  return items;
}

function byAlbum(rows) {
  const out = [];
  let key = null;
  rows.forEach((r, i) => {
    if (!r)
      return;
    const k = r.albumKey || r.album || '';
    if (k !== key) {
      key = k;
      out.push({ h: r.album || '' });
    }
    out.push({ r, i });
  });
  return numbered(out);
}

function albumLine(r) {
  return r.year ? (r.artist ? r.artist + ', ' : '') + r.year : r.artist || '';
}

function lastCol(rows) {
  const got = rows.filter(Boolean);
  return !got.length || got.some((r) => r.genre !== undefined) ? 'genre' : 'length';
}

function shares(view, w) {
  const d = w - BASE_W;
  const [a, b] = view === 'albums' ? [0, 0.658] : [0.15, 0.5];
  return [Math.round(d * a), Math.round(d * b), d];
}

function starts(view, w) {
  const [a, b] = shares(view, w);
  return view === 'albums' ? [57, 658 + b] : [57, 280 + a, 658 + b];
}

function cols(pane, art, gap) {
  return Math.max(1, Math.floor((pane - ROOM + gap) / (art + gap)));
}

function gridCols(view, w) {
  const [a, b] = shares(view, w);
  return view === 'albums' ? cols(568 + b, 157, 26) : cols(378 + b - a, 86, 20);
}

function tableScroll(x, content, w) {
  return Math.max(0, content - (w - 67 - x));
}

function jumpAt(sections, key) {
  const k = key.toLowerCase();
  const want = LETTERS.includes(k) ? k : /[\p{N}\p{P}\p{S}]/u.test(k) ? '#' : '';
  if (!want)
    return -1;
  const w = LETTERS.indexOf(want);
  let at = 0;
  let next = -1;
  for (const s of sections) {
    if (s.letter === want)
      return at;
    if (next < 0 && LETTERS.indexOf(s.letter) > w)
      next = at;
    at += s.rows || 0;
  }
  return next;
}

function albumsOf(rows) {
  const seen = new Map();
  for (const r of rows)
    if (r && r.albumKey && !seen.has(r.albumKey))
      seen.set(r.albumKey, { r: { name: r.album || '', key: r.albumKey, first: r.first, artist: r.albumArtist || r.artist } });
  return [...seen.values()];
}

export class Collection {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.pivot = 'collection';
    this.feeds = [];
    this.old = new Map();
    this.stack = new Map();
    this.tops = new Map();
    this.host = null;
    this.music.on('snap', () => this.reload());
    this.music.on('lib', () => this.libMoved());
    this.music.on('favs', () => {
      if (this.on() && this.emptied === this.host && this.music.favs.size)
        this.reload();
      else
        this.repaint();
    });
    this.music.on('track', () => this.repaint());
    app.on('STATE', () => this.spotMoved());
    app.stations.on((was) => this.airMoved(was));
    setInterval(() => this.tick(), 1000);
    app.player.on(() => {
      this.spotMoved();
      const t = app.view().track;
      const web = app.browser();
      if (t !== this.marked || web !== this.markedWeb) {
        this.marked = t;
        this.markedWeb = web;
        this.repaint();
      }
    });
    app.on('lost', () => this.leave());
    addEventListener('keydown', (e) => this.typed(e));
    app.on('authed', () => {
      this.noGenreAlbums = false;
      this.noAdded = false;
      this.addedBusy = false;
      this.probed = undefined;
    });
  }

  libMoved() {
    this.refresh();
    if (this.addedBusy) {
      this.addedBusy = false;
      this.reload();
    }
  }

  args() {
    const c = this.app.shell.cur;
    return c && c.page === 'collection' ? c.args : {};
  }

  subs() {
    const to = (view) => () => this.app.shell.go('collection', { view });
    const v = this.args().view;
    const out = [['music', 'music', to(v && v !== 'books' && v !== 'radio' ? v : 'artists')]];
    if (this.shelved)
      out.push(['books', 'books', to('books')]);
    if (this.airs(v))
      out.push(['radio', 'radio', to('radio')]);
    return out;
  }

  sub(args) {
    const v = this.view(args);
    return v === 'books' || v === 'radio' ? v : 'music';
  }

  async probe() {
    const snap = this.music.snap;
    if (snap === undefined || this.probed === snap)
      return;
    this.probed = snap;
    const p = new Pages(this.app, 'books', '', 1);
    await p.range(0, 1);
    p.drop();
    if (this.probed !== snap)
      return;
    if (p.stale) {
      this.probed = undefined;
      return;
    }
    const has = !p.error && p.total > 0;
    if (has === this.shelved)
      return;
    this.shelved = has;
    if (!this.on())
      return;
    if (this.args().view === 'books')
      this.reload();
    else
      this.app.shell.drawPivots();
  }

  views() {
    if (['books', 'radio'].includes(this.view(this.args())))
      return [];
    if (this.bare && ['artists', 'genres', 'albums', 'songs', 'folders'].includes(this.view(this.args())))
      return [];
    const lists = (b) => this.app.drag.target(b, {
      accept: (c) => !!c.drag && c.drag.kind === 'tracks',
      drop: (c) => this.music.addTo(c.drag.src),
    });
    return VIEWS.filter(([k]) => k !== 'playlists' || this.lists())
      .map(([k, label]) => [k, label, () => this.app.shell.go('collection', { view: k }),
        k === 'playlists' ? lists : null]);
  }

  lists() {
    return !(this.app.hello || {}).playlistsOff;
  }

  view(args) {
    if ((args.view === 'playlists' && !this.lists()) || (args.view === 'books' && this.shelved === false) ||
        (args.view === 'radio' && !this.airs('radio')))
      return 'artists';
    return args.view || 'artists';
  }

  airs(view) {
    return this.app.stations.shown || (view === 'radio' && this.airHeld);
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'collection';
  }

  leave(to) {
    this.moved = null;
    this.made = null;
    for (const f of this.feeds)
      f.drop();
    if (to !== 'collection') {
      this.airHeld = false;
      for (const f of [...this.feeds, ...[...this.stack.values()].map((k) => k.f)])
        this.tops.set(f.key, f.top || 0);
      for (const k of this.stack.values())
        k.f.drop();
      this.stack = new Map();
    }
    this.feeds = [];
    this.old = new Map();
    this.host = null;
  }

  stale(f) {
    if (!this.on())
      return;
    const a = this.args();
    if (f.book && f.snap === this.music.snap) {
      this.lastBook = null;
      this.app.shell.replace({ album: null });
      return;
    }
    if (f.parent && f.snap === this.music.snap && (a.artist || a.genre || a.album || a.pl || a.folder))
      this.app.shell.replace(ROOT);
  }

  reload() {
    if (this.on())
      this.app.shell.render(false);
  }

  refresh() {
    if (!this.on())
      return;
    for (const f of this.feeds)
      if (f.view === 'playlists' || f.view === 'favorites')
        f.make();
    if (this.emptied === this.host)
      this.reload();
  }

  repaint() {
    if (!this.on())
      return;
    for (const f of this.feeds)
      if (f.list)
        f.list.repaint();
  }

  feed(view, parent, group) {
    const key = view + '\n' + (parent || '') + '\n' + (group ? 'g' : '');
    const kept = this.stack.get(key);
    if (kept && !this.old.has(key)) {
      this.stack.delete(key);
      this.old.set(key, kept.f);
    }
    let f = this.old.get(key);
    if (f && !f.p.stale && !f.p.error && f.snap === this.music.snap) {
      this.old.delete(key);
      f.list = null;
      f.ears = [];
      f.group = group || null;
      if (f.group && f.items.length)
        f.items = f.group(f.p.rows);
      f.fresh = false;
    } else {
      f = new Feed(this, view, parent, group);
      f.fresh = true;
    }
    f.key = key;
    this.feeds.push(f);
    return f;
  }

  attach(f, list) {
    f.list = list;
    f.want = f.top || (PHONE && this.tops.get(f.key)) || 0;
    this.tops.delete(f.key);
    list.addEventListener('scroll', () => {
      if (f.list !== list)
        return;
      f.top = list.scrollTop;
      f.want = 0;
    });
    if (f.fresh && !this.entering)
      list.classList.add(list.classList.contains('grid') ? 'gal-in' : 'list-in');
    list.resize(f.count());
    f.seat();
    return list;
  }

  fit(host, v) {
    PHONE = themes.form() === 'phone';
    W = host.clientWidth;
    Y1 = host.clientHeight - (PHONE ? PHONE_BOTTOM : BOTTOM);
    H = Y1 - Y0;
    TY1 = host.clientHeight - TABLE_BOTTOM;
    [S1, S2, D] = shares(v, W);
    P = PHONE ? [57, 57, 57] : starts(v, W);
    SIDE = Math.max(D - S2, NAME_MIN - NAME_W);
  }

  pane(o) {
    return PHONE ? { ...o, x: 31, w: W - 63, bar: W - 29, pitch: TALL, inner: undefined, hbar: null } : o;
  }

  mid(o) {
    if (PHONE)
      return { x: 47, w: W - 76, bar: W - 29, ix: 10, top: 5, art: 86, gap: 20,
        cols: Math.max(1, Math.floor((W - 76 - 10 + 20) / 106)), sub: (r) => r.artist || '', ...o };
    return { x: 260 + S1, w: 354 + S2 - S1, bar: 614 + S2, ix: 26, top: 5, cols: gridCols('artists', W), art: 86, gap: 20,
      sub: (r) => r.artist || '', ...o };
  }

  resized() {
    if (this.on())
      this.app.shell.render(false);
  }

  render(host, args, entering) {
    const v = this.view(args);
    this.probe();
    this.fit(host, v === 'books' ? 'albums' : v);
    this.entering = !!entering;
    this.app.drag.target(host, { area: true, accept: (c) => c.ext, drop: (c) => this.app.device.dropMusic(c.e.dataTransfer) });
    this.old = new Map(this.feeds.map((f) => [f.key, f]));
    this.feeds = [];
    this.host = host;
    this.emptied = null;
    this.jumper = null;
    this.plSongs = null;
    this.live = null;
    this.air = null;
    this.airHeld = v === 'radio';
    for (const [k, kept] of this.stack)
      if (kept.view !== v) {
        kept.f.drop();
        this.stack.delete(k);
      }
    if (v !== 'search')
      host.appendChild(this.app.device.upnote());
    if (v === 'radio')
      this.radio(host);
    else if (PHONE)
      this.stacked(host, args, v);
    else if (v === 'artists')
      this.artists(host, args);
    else if (v === 'genres')
      this.genres(host, args);
    else if (v === 'albums')
      this.albums(host, args);
    else if (v === 'songs')
      this.songs(host);
    else if (v === 'playlists')
      this.playlists(host, args);
    else if (v === 'folders')
      this.folders(host, args);
    else if (v === 'books')
      this.books(host, args);
    else if (v === 'search')
      this.search(host, args);
    for (const f of this.old.values())
      f.drop();
    this.old = new Map();
  }

  pick(args) {
    this.made = null;
    if (!PHONE) {
      this.app.shell.replace(args);
      return;
    }
    const v = this.view(this.args());
    for (const f of this.feeds) {
      f.list = null;
      f.ears = [];
      this.stack.set(f.key, { f, view: v });
    }
    this.feeds = [];
    this.app.shell.go('collection', Object.assign({}, this.args(), args));
  }

  stacked(host, args, v) {
    if (args.album && (v === 'artists' || v === 'genres' || v === 'albums' || v === 'search'))
      this.side(host, ...this.tracks(args));
    else if (v === 'artists' && args.artist)
      this.artistGrid(host, args, args.artist);
    else if (v === 'genres' && args.genre)
      this.genreGrid(host, args, args.genre, null);
    else if (v === 'artists' || v === 'genres')
      this.names(host, this.feed(v, ''), v, 'A-Z', null,
        (r) => this.pick(v === 'artists' ? { artist: r.key, album: null } : { genre: r.key, album: null }));
    else if (v === 'albums')
      this.albumGrid(host, args, 57, this.mid({ sub: albumLine }));
    else if (v === 'songs')
      this.songs(host);
    else if (v === 'playlists')
      this.playlists(host, args);
    else if (v === 'folders')
      this.folders(host, args);
    else if (v === 'books' && args.album)
      this.chapters(host, args.album);
    else if (v === 'books')
      this.shelf(host, args, this.mid());
    else if (v === 'search')
      this.found(host, args);
  }

  jumps(f, list, go) {
    const j = { f, go };
    if (!this.jumper)
      this.jumper = j;
    const take = () => {
      this.jumper = j;
    };
    list.addEventListener('pointerdown', take);
    list.addEventListener('focusin', take);
  }

  rows(list) {
    return (at) => {
      list.scrollTop = at * list.pitch;
      list.repaint();
      const row = [...list.firstChild.children].find((x) => parseFloat(x.style.top) === at * list.pitch);
      if (row)
        row.focus();
    };
  }

  typed(e) {
    if (!this.on() || e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey || e.key.length !== 1 || e.key === ' ')
      return;
    const t = (e.target.tagName || '').toLowerCase();
    if (t === 'input' || t === 'textarea' || t === 'select' || this.app.menu.shown ||
      this.app.shell.overlay.classList.contains('on'))
      return;
    const j = this.jumper;
    const at = j && !j.f.group && j.f.p && j.f.p.sections ? jumpAt(j.f.p.sections, e.key) : -1;
    if (at < 0)
      return;
    e.preventDefault();
    j.go(at);
  }

  goAlbum(r) {
    this.app.shell.go('collection', { view: 'albums', album: { key: r.albumKey, name: r.album || '' } });
  }

  goArtist(name) {
    this.app.shell.go('collection', { view: 'artists', artist: name });
  }

  count(f, x, noun, sort) {
    const word = () => (typeof sort === 'function' ? sort() : sort);
    const h = head(this.host, x, 165, f.total(), noun, word());
    f.ears.push(() => {
      const n = f.total();
      if (n !== null && n !== undefined)
        h.firstChild.textContent = n + ' ' + (n === 1 ? noun.replace(/s$/, '') : noun);
      if (h.lastChild !== h.firstChild)
        h.lastChild.textContent = ' ' + word();
    });
    return h;
  }

  albumGrid(host, args, x, o) {
    const can = !this.noAdded && !this.addedBusy && L.V.VIEW && L.V.VIEW.albumsAdded !== undefined;
    const added = can && this.albumSort !== 'az';
    const al = this.feed(added ? 'albumsAdded' : 'albums', '');
    al.quiet = added ? L.E.badValue : undefined;
    if (added)
      al.ears.push(() => {
        if (al.p.error && al.p.error.code === L.E.badValue && !this.noAdded) {
          this.noAdded = true;
          this.reload();
        } else if (al.p.held && !this.addedBusy) {
          this.addedBusy = true;
          this.reload();
        }
      });
    const h = this.count(al, x, 'albums', added ? 'by date added' : 'A-Z');
    const sw = h.lastChild;
    const next = () => {
      const kept = document.activeElement === sw;
      this.albumSort = added ? 'az' : 'added';
      this.reload();
      const again = kept && this.host && [...this.host.querySelectorAll('[data-fk]')].find((x) => x.dataset.fk === 'albumsort');
      if (again)
        again.focus();
    };
    if (can) {
      sw.classList.add('pick');
      sw.tabIndex = 0;
      sw.setAttribute('role', 'button');
      sw.dataset.fk = 'albumsort';
      sw.onclick = next;
      sw.onkeydown = (e) => {
        if (e.key !== 'Enter' && e.key !== ' ')
          return;
        e.preventDefault();
        next();
      };
    }
    this.grid(host, al, args, o);
  }

  tracks(args, view, parent, sort) {
    if (args.album) {
      const name = args.album.name || '';
      return [this.feed('albumTracks', args.album.key, (rows) => numbered([{ h: name }, ...flat(rows)])), 'by album'];
    }
    return [this.feed(view, parent, sort === 'by album' ? byAlbum : null), sort];
  }

  artists(host, args) {
    const a = args.artist;
    this.names(host, this.feed('artists', ''), 'artists', 'A-Z', a,
      (r) => this.pick({ artist: a === r.key ? null : r.key, album: null }));
    if (a) {
      this.artistGrid(host, args, a);
      divider(host, 624 + S2, Y0, Y1);
      this.side(host, ...this.tracks(args, 'artistSongs', a, 'by album'));
      return;
    }
    this.albumGrid(host, args, P[1], this.mid());
    divider(host, 624 + S2, Y0, Y1);
    this.side(host, ...this.tracks(args, 'songs', '', 'A-Z'));
  }

  artistGrid(host, args, a) {
    const al = this.feed('artistAlbums', a, flat);
    this.count(al, P[1], 'albums', 'by release year');
    const one = al.items.length < 2;
    al.ears.push(() => {
      if (al.items.length && (al.items.length < 2) !== one)
        this.reload();
    });
    const sub = (r) => (r.year ? String(r.year) : '');
    this.grid(host, al, args, this.mid(one ? { ix: 26, top: 10, cols: 1, art: 159, framed: true, sub } : { sub }));
  }

  genres(host, args) {
    const g = args.genre;
    this.names(host, this.feed('genres', ''), 'genres', 'A-Z', g,
      (r) => this.pick({ genre: g === r.key ? null : r.key, album: null }));
    if (!g) {
      this.albumGrid(host, args, P[1], this.mid());
      divider(host, 624 + S2, Y0, Y1);
      this.side(host, ...this.tracks(args, 'songs', '', 'A-Z'));
      return;
    }
    const songs = this.feed('genres', g, flat);
    this.genreGrid(host, args, g, songs);
    divider(host, 624 + S2, Y0, Y1);
    this.side(host, ...(args.album ? this.tracks(args) : [songs, 'A-Z']));
  }

  genreGrid(host, args, g, songs) {
    if (!this.noGenreAlbums) {
      const ga = this.feed('genreAlbums', g);
      ga.quiet = L.E.badValue;
      ga.ears.push(() => {
        if (ga.p.error && ga.p.error.code === L.E.badValue && !this.noGenreAlbums) {
          this.noGenreAlbums = true;
          this.reload();
        }
      });
      this.count(ga, P[1], 'albums', 'A-Z');
      this.grid(host, ga, args, this.mid());
      return;
    }
    const from = songs || this.feed('genres', g, flat);
    const albums = {
      items: [], list: null, ears: [], count: () => albums.items.length, row: (k) => (albums.items[k] || {}).r,
    };
    const h = head(host, P[1], 165, null, 'albums', 'A-Z');
    from.ears.push(() => {
      albums.items = albumsOf(from.p.rows);
      const n = albums.items.length;
      h.firstChild.textContent = n + ' ' + (n === 1 ? 'album' : 'albums');
      albums.list.resize(n);
      albums.list.repaint();
    });
    this.grid(host, albums, args, this.mid());
    from.update();
  }

  albums(host, args) {
    this.albumGrid(host, args, 57, this.wide(albumLine));
    divider(host, 624 + S2, Y0, Y1);
    this.side(host, ...this.tracks(args, 'songs', '', 'A-Z'));
  }

  wide(sub) {
    return { x: 47, w: 567 + S2, bar: 614 + S2, ix: 10, top: 0, cols: gridCols('albums', W), art: 157, gap: 26, pitch: 215, sub };
  }

  books(host, args) {
    if (args.album === undefined && this.lastBook)
      args = { ...args, album: this.lastBook };
    this.lastBook = args.album || null;
    this.shelf(host, args, this.wide((r) => r.artist || ''));
    divider(host, 624 + S2, Y0, Y1);
    if (args.album) {
      this.chapters(host, args.album);
      return;
    }
    const box = place(el('div', 'vlist side'), 632 + S2, Y0, 309 + D - S2, H);
    box.appendChild(el('div', 'empty f-z10', 'Pick a book.'));
    host.appendChild(box);
  }

  shelf(host, args, o) {
    const f = this.feed('books', '');
    f.quiet = L.E.badValue;
    this.count(f, 57, 'books', 'A-Z');
    this.grid(host, f, args, { ...o, book: true });
  }

  chapters(host, book) {
    const x = P[P.length - 1];
    const f = this.feed('albumTracks', book.key, (rows) => {
      const at = rows.findIndex((r) => r && r.spotMs !== undefined);
      return [{ h: book.name || '' }, ...flat(rows).map((it) => ({ ...it, past: it.i < at }))];
    });
    f.book = book.key;
    const h = head(host, x, 165, f.total(), 'chapters', '');
    f.ears.push(() => {
      const n = f.total();
      if (n !== null && n !== undefined)
        h.firstChild.textContent = n + (n === 1 ? ' chapter' : ' chapters');
      if (f.placed || !f.items.length)
        return;
      f.placed = true;
      const k = f.items.findIndex((it) => it.r && (it.r.spotMs !== undefined || this.music.playing(it.r)));
      if (!f.top && k > ABOVE)
        f.want = HEAD_ROW + (k - 1 - ABOVE) * pitch;
    });
    const pitch = PHONE ? TALL : ROW;
    const list = this.attach(f, vlist(host, {
      ...this.pane({ x: 632 + S2, y: Y0, w: 309 + D - S2, h: H, bar: 947 + D, line: true }),
      cls: 'side', size: (k) => (f.items[k] && f.items[k].h !== undefined ? HEAD_ROW : pitch),
      row: (k) => {
        const it = f.item(k);
        if (it && it.h !== undefined) {
          const g = el('div', 'lrow ghead f-z14');
          g.appendChild(PHONE ? bidi('span', 't', it.h) : place(bidi('span', 't side', it.h), null, null, NAME_W + SIDE));
          return g;
        }
        return this.chapter(f, it ? it.r : undefined, it ? it.i : k, it && it.past);
      },
    }));
    if (!f.fresh)
      f.make();
    f.update();
    return list;
  }

  chapter(f, r, i, past) {
    const row = el('div', PHONE ? 'lrow' : 'lrow num f-sb10');
    if (!r)
      return row;
    const now = this.music.playing(r);
    if (now)
      row.classList.add('playing');
    else if (past)
      row.classList.add('past');
    if (f.sel === i)
      row.classList.add('sel');
    this.grey(row, r);
    row.dir = 'auto';
    const d = r.durationMs || 0;
    const left = () => {
      const at = now ? this.app.transport.position() : r.spotMs;
      return at === undefined ? clock(d) : '-' + clock(Math.max(0, d - at));
    };
    let time;
    if (PHONE) {
      const p = pair(r.name, left());
      time = p.lastChild;
      row.appendChild(p);
    } else {
      time = place(el('span', 'len', left()), null, null, TIME_W);
      add(row, el('span', 'tn f-z14', String(i + 1).padStart(2, '0')),
        place(el('span', 't side', r.name), null, null, NAME_W - TIME_W + SIDE), time);
    }
    if (now)
      this.live = { time, left };
    row.onclick = () => {
      f.sel = i;
      f.list.repaint();
    };
    const play = () => this.music.playChapter(f.book, i);
    row.ondblclick = play;
    row.oncontextmenu = (e) => {
      f.sel = i;
      f.list.repaint();
      this.app.menu.open(e, [
        ['Play', play],
        ['Add to Now Playing', () => this.music.queue({ track: [r.first] }, [r])],
        ['Play next', () => this.music.playNext([r])],
        ['Properties', () => this.music.props(r.first)],
      ]);
    };
    return keyed(row);
  }

  tick() {
    const l = this.live;
    if (l && l.time.isConnected)
      l.time.textContent = l.left();
  }

  spotMoved() {
    const s = this.app.view();
    const mark = String(s.track) + !!s.playing + !!s.browser;
    if (mark === this.spotMark)
      return;
    this.spotMark = mark;
    clearTimeout(this.spotT);
    this.spotT = setTimeout(() => {
      for (const f of this.on() ? this.feeds : [])
        if (f.book)
          f.make();
    }, SPOT_MS);
  }

  bookItems(r, off) {
    const key = r.key;
    return [
      ['Play', off ? null : () => this.music.play('albumTracks', key, 0)],
      ['Start over', off ? null : () => this.music.playChapter(key, 0)],
      ['Add to Now Playing', off ? null : () => this.music.queue({ view: 'albumTracks', parent: key })],
      ['Pin to Quickplay', () => this.music.pin('album', key, true)],
    ];
  }

  search(host, args) {
    const q = args.q || '';
    host.classList.add('results');
    host.appendChild(add(el('div', 'qhead'), el('span', 'k', 'results for '), el('span', 'q', q)));
    const ar = this.feed('searchArtists', q);
    this.names(host, ar, 'artists', '', null, (r) => this.app.shell.go('collection', { view: 'artists', artist: r.key }));
    const al = this.feed('searchAlbums', q);
    this.count(al, P[1], 'albums', '');
    this.grid(host, al, args, this.mid());
    divider(host, 624 + S2, Y0, Y1);
    const [sf, sort] = this.tracks(args, 'searchSongs', q, '');
    const none = place(el('div', 'lrow none f-sb10', 'No results for ' + q), null, 0);
    const blank = () => {
      if (!args.album && [ar, al, sf].every((f) => f.total() === 0))
        ar.list.appendChild(none);
      else
        none.remove();
    };
    for (const f of [ar, al, sf])
      f.ears.push(blank);
    this.side(host, sf, sort);
    blank();
  }

  names(host, f, noun, sort, picked, click) {
    this.count(f, 57, noun, sort);
    const list = this.attach(f, vlist(host, {
      ...this.pane({ x: 31, y: Y0, w: 215 + S1, h: H, bar: 249 + S1 }), cls: 'names',
      row: (i) => this.nameRow(f, f.p.get(i), noun, picked, click),
    }));
    this.jumps(f, list, this.rows(list));
    if (!PHONE)
      divider(host, 259 + S1, Y0, Y1);
  }

  nameRow(f, r, noun, picked, click) {
    const songs = f.view === 'genres' ? 'genres' : 'artistSongs';
    const row = el('div', rowCls());
    if (!r)
      return row;
    if (picked === r.key)
      row.classList.add('sel');
    row.appendChild(bidi('span', 't', r.name));
    row.dataset.fk = noun + '\n' + r.key;
    row.onclick = () => click(r);
    row.ondblclick = () => this.music.play(songs, r.key, 0);
    this.draggable(row, { view: songs, parent: r.key }, r.name);
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.music.play(songs, r.key, 0)],
      ['Add to Now Playing', () => this.music.queue({ view: songs, parent: r.key })],
      this.lists() ? ['Add to playlist', () => this.music.addTo({ view: songs, parent: r.key })] : null,
      songs === 'artistSongs' ? ['Pin to Quickplay', () => this.music.pin('artist', r.key, true)] : null,
    ]);
    return keyed(row);
  }

  found(host, args) {
    const q = args.q || '';
    host.classList.add('results');
    host.appendChild(add(el('div', 'qhead'), el('span', 'k', 'results for '), el('span', 'q', q)));
    const parts = [this.feed('searchArtists', q), this.feed('searchAlbums', q), this.feed('searchSongs', q)];
    const nouns = ['artists', 'albums', 'songs'];
    let at = [0, 1, 2];
    const list = vlist(host, {
      ...this.pane({ y: Y0, h: H, line: true }), cls: 'side',
      size: (i) => (at.includes(i) ? HEAD_ROW : TALL),
      row: (i) => {
        const k = at.filter((x) => x <= i).length - 1;
        const f = parts[k];
        const j = i - at[k] - 1;
        if (j < 0) {
          const n = f.total();
          const g = el('div', 'lrow ghead f-z14');
          g.appendChild(el('span', 't', (n === null || n === undefined ? '' : n + ' ') +
            (n === 1 ? nouns[k].replace(/s$/, '') : nouns[k])));
          return g;
        }
        if (k === 0)
          return this.nameRow(f, f.p.get(j), 'artists', null,
            (r) => this.app.shell.go('collection', { view: 'artists', artist: r.key }));
        if (k === 1)
          return this.albumRow(f.p.get(j), args);
        return this.song(f, f.p.get(j), j, true);
      },
    });
    const resize = list.resize;
    list.resize = () => {
      let from = 0;
      at = parts.map((f) => {
        const s = from;
        from += 1 + f.count();
        return s;
      });
      resize(parts.every((f) => f.total() === 0) ? 0 : from);
    };
    for (const f of parts)
      f.list = list;
    this.attach(parts[2], list);
    const none = place(el('div', 'lrow none f-sb14', 'No results for ' + q), null, 0);
    const blank = () => {
      if (parts.every((f) => f.total() === 0))
        list.appendChild(none);
      else
        none.remove();
    };
    for (const f of parts)
      f.ears.push(blank);
    blank();
  }

  albumRow(r, args) {
    const row = el('div', 'lrow');
    if (!r)
      return row;
    const key = r.key;
    const off = r.codec !== undefined && this.music.off({ codec: r.codec });
    if (off) {
      row.classList.add('off');
      row.title = 'not playable here';
    }
    row.appendChild(pair(r.name, r.artist || ''));
    row.onclick = () => this.pick({ album: { key, name: r.name } });
    row.ondblclick = off ? null : () => this.music.play('albumTracks', key, 0);
    row.oncontextmenu = (e) => this.app.menu.open(e, this.albumItems(r, args, off));
    this.draggable(row, { view: 'albumTracks', parent: key }, r.name);
    row.dataset.fk = 'album\n' + key;
    return keyed(row);
  }

  albumItems(r, args, off) {
    const key = r.key;
    return [
      ['Play', off ? null : () => this.music.play('albumTracks', key, 0)],
      ['Add to Now Playing', off ? null : () => this.music.queue({ view: 'albumTracks', parent: key })],
      this.lists() ? ['Add to playlist', () => this.music.addTo({ view: 'albumTracks', parent: key })] : null,
      ['Pin to Quickplay', () => this.music.pin('album', key, true)],
      r.noDelete || r.count === undefined ? null : ['Edit tags', () => this.music.tags.album(r)],
      r.artist && r.artist !== args.artist ? ['Go to artist', () => this.goArtist(r.artist)] : null,
      r.noDelete || r.count === undefined ? null : ['Move to trash', () => this.music.trash(r, true)],
    ];
  }

  grid(host, f, args, o) {
    const n = () => Math.ceil(f.count() / o.cols);
    const pitch = o.pitch || o.art + CAPTION + GRID_GAP;
    const lift = Math.max(0, RING - o.top);
    const pad = o.top + lift;
    const go = (k, key) => {
      const to = k + ({ ArrowLeft: -1, ArrowRight: 1, ArrowUp: -o.cols, ArrowDown: o.cols }[key] || 0);
      const sc = f.list;
      if (to < 0 || to >= f.count() || !sc)
        return;
      const y = pad + Math.floor(to / o.cols) * pitch;
      if (y < sc.scrollTop || y + pitch > sc.scrollTop + H + lift) {
        sc.scrollTop = y < sc.scrollTop ? y : y + pitch - H - lift;
        sc.repaint();
      }
      const t = [...sc.querySelectorAll('.atile')].find((x) => x.dataset.i === String(to));
      if (t)
        t.focus();
    };
    f.list = vlist(host, {
      x: o.x, y: Y0 - lift, w: o.w, h: H + lift, bar: o.bar, barFrom: Y0, pitch, pad, cls: 'grid',
      row: (line) => {
        const g = el('div', 'gline');
        for (let c = 0; c < o.cols; c++) {
          const k = line * o.cols + c;
          if (k >= f.count())
            break;
          const t = this.tile(f.row(k), args, o, k, go);
          place(t, o.ix + c * (o.art + o.gap), 0, o.art);
          g.appendChild(t);
        }
        return g;
      },
    });
    const resize = f.list.resize;
    f.list.resize = () => resize(n());
    this.attach(f, f.list);
    this.jumps(f, f.list, (at) => go(at, null));
  }

  tile(r, args, o, k, go) {
    const t = el('div', 'atile' + (o.art > 100 ? ' big' : '') + (o.framed ? ' framed' : ''));
    t.dir = 'auto';
    t.dataset.i = String(k);
    const box = el('div', 'art');
    place(box, null, null, o.art, o.art);
    t.appendChild(box);
    if (!r)
      return t;
    const key = r.key;
    if (args.album && args.album.key === key)
      t.classList.add('sel');
    const off = r.codec !== undefined && this.music.off({ codec: r.codec });
    if (off) {
      t.classList.add('off');
      t.title = 'not playable here';
    }
    this.paint(box, r.first, o.art);
    const play = add(el('button', 'ovplay'), icon('ov-play'));
    play.tabIndex = -1;
    play.setAttribute('aria-label', 'Play');
    play.onclick = (e) => {
      e.stopPropagation();
      this.music.play('albumTracks', key, 0);
    };
    play.ondblclick = (e) => e.stopPropagation();
    add(t, el('div', 't f-sb8', r.name), el('div', 'a f-z8', o.sub(r)), add(place(el('div', 'ov'), null, null, o.art, o.art), play));
    t.onclick = () => this.pick({ album: args.album && args.album.key === key ? null : { key, name: r.name } });
    t.ondblclick = off ? null : () => this.music.play('albumTracks', key, 0);
    t.oncontextmenu = (e) => this.app.menu.open(e, o.book ? this.bookItems(r, off) : this.albumItems(r, args, off));
    if (!o.book)
      this.draggable(t, { view: 'albumTracks', parent: key }, r.name);
    t.dataset.fk = 'album\n' + key;
    return keyed(t, go ? (keyName) => go(k, keyName) : null);
  }

  paint(box, first, px) {
    noart(box);
    if (first === undefined)
      return;
    const put = (url) => {
      const img = el('img');
      img.alt = '';
      img.src = url;
      clear(box).appendChild(img);
    };
    const have = this.music.art.peek(first, px);
    if (have)
      put(have);
    else
      this.music.art.get(first, px).then((url) => {
        if (url && box.isConnected)
          put(url);
      });
  }

  side(host, f, sort) {
    const x = P[P.length - 1];
    this.count(f, x, 'songs', sort);
    if (!PHONE && W - 55 - x >= ICONS_MIN) {
      const hf = el('i', 'hicon hfav');
      hf.appendChild(icon('heart'));
      place(hf, (W - 55 - x === ICONS_MIN ? 902 : 898) + D);
      host.appendChild(hf);
    }
    const w = 309 + D - S2;
    const inner = 309 + SIDE;
    const pitch = PHONE ? TALL : ROW;
    this.watch(f);
    const list = this.attach(f, vlist(host, {
      ...this.pane({ x: 632 + S2, y: Y0, w, h: H, bar: 947 + D, line: true, inner,
        hbar: inner > w ? { y: Y1 + 1, x1: 944 + D } : null }),
      cls: 'side', size: f.group ? (k) => (f.items[k] && f.items[k].h !== undefined ? HEAD_ROW : pitch) : null,
      row: (k) => {
        const it = f.item(k);
        if (it && it.h !== undefined) {
          const g = el('div', 'lrow ghead f-z14');
          g.appendChild(PHONE ? bidi('span', 't', it.h) : place(bidi('span', 't side', it.h), null, null, NAME_W + SIDE));
          return g;
        }
        return this.song(f, it ? it.r : undefined, it ? it.i : k, true, it && it.num);
      },
    }));
    this.jumps(f, list, this.rows(list));
    f.update();
  }

  song(f, r, i, side, num) {
    const row = el('div', PHONE ? 'lrow' : 'lrow f-sb10');
    if (!r)
      return row;
    if (this.music.playing(r))
      row.classList.add('playing');
    if (f.sel === i)
      row.classList.add('sel');
    this.grey(row, r);
    this.draggable(row, { track: [r.first] }, r.name);
    if (PHONE) {
      row.dir = 'auto';
      add(row, pair(r.name, r.artist || ''), this.heart(r));
    } else if (side) {
      row.dir = 'auto';
      if (num) {
        row.classList.add('num');
        row.appendChild(el('span', 'tn f-z14', r.trackNo !== undefined ? String(r.trackNo).padStart(2, '0') : ''));
      }
      add(row, place(el('span', 't side', r.name), null, null, NAME_W - (num ? 30 : 0) + SIDE), this.heart(r));
    } else {
      const last = f.col === 'genre' ? r.genre || '' : f.col === 'albumArtist' ? r.albumArtist || ''
        : r.durationMs ? clock(r.durationMs) : '';
      for (const [cls, v] of [['c1', r.name], ['c2', r.artist || ''], ['c3', r.album || ''], ['c4', last]])
        row.appendChild(bidi('span', 'c ' + cls, v));
      const h = this.heart(r);
      h.classList.add('c5');
      row.appendChild(h);
    }
    row.onclick = () => {
      f.sel = i;
      f.list.repaint();
    };
    row.ondblclick = () => this.music.play(f.view, f.parent, i);
    row.oncontextmenu = (e) => {
      f.sel = i;
      f.list.repaint();
      this.app.menu.open(e, this.items(f, r, i));
    };
    return keyed(row);
  }

  grey(row, r) {
    if (this.music.off(r)) {
      row.classList.add('off');
      row.title = 'not playable here';
    }
  }

  items(f, r, i) {
    const id = r.first;
    const out = [
      ['Play', () => this.music.play(f.view, f.parent, i)],
      ['Add to Now Playing', () => this.music.queue({ track: [id] }, [r])],
      ['Play next', () => this.music.playNext([r])],
      this.lists() ? ['Add to playlist', () => this.music.addTo({ track: [id] })] : null,
      r.book ? null : [HEARTS[this.music.heart(id)].act, () => this.music.toggle(id)],
      ['Pin to Quickplay', () => this.music.pin('song', r.key, true)],
      ['Properties', () => this.music.props(id)],
      r.noDelete || r.book ? null : ['Edit tags', () => this.music.tags.song(id, r.durationMs)],
      r.albumKey ? ['Go to album', () => this.goAlbum(r)] : null,
      r.artist ? ['Go to artist', () => this.goArtist(r.artist)] : null,
      r.noDelete ? null : ['Move to trash', () => this.music.trash(r, false)],
    ];
    const list = f.view === 'favorites' || (f.view === 'playlists' && f.parent);
    if (list && f.writable) {
      out.push('-', ['Move up', i > 0 ? () => this.reorder(f, i, i - 1) : null]);
      out.push(['Move down', i + 1 < f.count() ? () => this.reorder(f, i, i + 1) : null]);
      if (f.view === 'playlists')
        out.push(['Remove from playlist', () => this.app.request('PL_EDIT', { op: 'remove', source: f.parent, row: i,
          track: [id], libRev: this.libRev() }).catch(this.music.fail('playlist'))]);
    }
    return out;
  }

  libRev() {
    const m = this.moved;
    return m && m.base === this.music.lib ? m.rev : this.music.lib;
  }

  async reorder(f, i, j) {
    const r = f.p.get(i);
    if (!r || i === j || (f.moving !== undefined && f.moving !== this.music.lib))
      return;
    const target = f.view === 'favorites' ? { favorites: true } : { source: f.parent };
    const base = this.music.lib;
    const tok = {};
    f.moving = tok;
    let rep;
    try {
      rep = await this.app.request('PL_EDIT', Object.assign({ op: 'move', row: i, track: [r.first], libRev: this.libRev(),
        to: j }, target));
    } catch (e) {
      if (f.moving === tok)
        f.moving = undefined;
      this.music.fail('playlist')(e);
      return;
    }
    if (rep.libRev !== undefined)
      this.moved = { base, rev: rep.libRev };
    if (f.moving === tok)
      f.moving = rep.libRev;
    f.sel = j;
    if (f.list)
      f.list.repaint();
  }

  nudge(d) {
    const f = this.plSongs;
    if (!this.on() || !f || !f.writable || f.sel === undefined || f.sel === null)
      return;
    const j = f.sel + d;
    if (j >= 0 && j < f.count())
      this.reorder(f, f.sel, j);
  }

  draggable(node, src, label) {
    node.draggable = true;
    node.addEventListener('dragstart', (e) => this.app.drag.begin(e, { kind: 'tracks', src }, label || ''));
  }

  heart(r) {
    if (r.book)
      return el('i');
    const h = this.music.heart(r.first);
    const b = el('button', 'fav' + (h !== 'none' ? ' on' : ''));
    b.tabIndex = -1;
    b.setAttribute('aria-label', HEARTS[h].act);
    b.appendChild(icon(h === 'disliked' ? 'heart-broken' : 'heart'));
    b.onclick = (e) => {
      e.stopPropagation();
      this.music.toggle(r.first);
    };
    return b;
  }

  songs(host) {
    const f = this.feed('songs', '');
    this.watch(f);
    if (PHONE) {
      this.count(f, 57, 'songs', 'A-Z');
      const rows = this.attach(f, vlist(host, {
        ...this.pane({ y: Y0, h: H, line: true }), cls: 'side', row: (i) => this.song(f, f.p.get(i), i, true),
      }));
      this.jumps(f, rows, this.rows(rows));
      f.update();
      return;
    }
    const over = tableScroll(31, SONGS_W, W) > 0;
    const end = over ? TY1 - HBAR : TY1;
    const clip = el('div', 'hclip');
    place(clip, 31, 160, W - 98, TY1 - 160);
    const pan = el('div', 'hpan');
    place(pan, -31, -160);
    clip.appendChild(pan);
    const hd = el('div', 'shead f-caps8');
    let lastHead = null;
    const heads = [['song', 57, true], ['song artist', 305], ['album', 505], ['length', 705]];
    for (const [label, x, arrow] of heads) {
      const h = el('span', 'h', label);
      place(h, x);
      if (arrow)
        h.appendChild(el('i', 'asc'));
      hd.appendChild(h);
      lastHead = h;
    }
    pan.appendChild(hd);
    const col = () => (this.colPick === 'length' || this.colPick === 'albumArtist' ? this.colPick : lastCol(f.p.rows));
    f.col = col();
    f.ears.push(() => {
      f.col = col();
      lastHead.textContent = LAST[f.col];
    });
    lastHead.textContent = LAST[f.col];
    const show = (c) => () => {
      this.colPick = c;
      f.col = col();
      lastHead.textContent = LAST[f.col];
      f.list.repaint();
    };
    const choose = el('button', 'btn f-b7 choose', 'choose columns');
    choose.onclick = () => {
      const r = choose.getBoundingClientRect();
      this.app.menu.open({ clientX: r.left, clientY: r.bottom, preventDefault: () => {} }, [
        ['Genre', f.col !== 'genre' && lastCol(f.p.rows) === 'genre' ? show('genre') : null],
        ['Length', f.col !== 'length' ? show('length') : null],
        ['Album artist', f.col !== 'albumArtist' ? show('albumArtist') : null],
      ]);
    };
    host.appendChild(choose);
    const hf = el('i', 'hicon hfav songs');
    hf.appendChild(icon('heart'));
    pan.appendChild(hf);
    for (const x of [291, 491, 691, 831, 856])
      divider(pan, x, Y0, end, 'col');
    const list = this.attach(f, vlist(host, {
      x: 31, y: Y0, w: Math.min(SONGS_W, W - 98), h: end - Y0, bar: 947 + D, barEnd: TY1 - 11, line: true, inner: SONGS_W,
      hbar: over ? { y: TY1 - 10, x1: 944 + D } : null, cls: 'songs', row: (i) => this.song(f, f.p.get(i), i, false),
    }));
    this.jumps(f, list, this.rows(list));
    list.addEventListener('scroll', () => place(pan, -31 - list.scrollLeft));
    host.appendChild(clip);
    f.update();
  }

  playlists(host, args) {
    const pl = args.pl || null;
    if (PHONE && pl) {
      this.plTable(host, pl, 57);
      return;
    }
    const lists = this.feed('playlists', '');
    lists.extra = 1;
    const none = () => lists.p.total === 0 && !this.music.favs.size;
    lists.ears.push(() => {
      if (none())
        this.empty(host);
      const k = this.made;
      if (k && lists.p.rows.some((r) => r && r.key === k)) {
        this.made = null;
        this.pick({ pl: { key: k, writable: true } });
      }
    });
    this.count(lists, 57, 'playlists', 'A-Z');
    const make = el('button', 'btn f-b7 press newpl', 'new playlist');
    make.onclick = () => this.newList();
    host.appendChild(make);
    this.attach(lists, vlist(host, {
      ...this.pane({ x: 31, y: Y0, w: 215 + S1, h: H - make.offsetHeight - LIST_GAP, bar: 249 + S1 }), cls: 'names',
      row: (i) => (i === 0 ? this.favRow(pl) : this.listRow(lists.p.get(i - 1), pl)),
    }));
    if (PHONE) {
      if (none())
        this.empty(host);
      return;
    }
    divider(host, 259 + S1, Y0, Y1);
    const x = 274 + S1;
    if (!pl) {
      const box = el('div', 'vlist plsongs');
      place(box, x, Y0, Math.min(PL_W, W - 67 - x), H);
      box.appendChild(el('div', 'empty f-z10', 'Pick a playlist.'));
      host.appendChild(box);
      if (none())
        this.empty(host);
      return;
    }
    this.plTable(host, pl, x);
    if (none())
      this.empty(host);
  }

  plTable(host, pl, x) {
    const songs = pl.fav ? this.feed('favorites', '') : this.feed('playlists', pl.key);
    songs.writable = pl.writable;
    this.plSongs = songs;
    this.table(host, songs, x, {
      list: pl.fav ? FAV_LIST : pl.key, empty: 'This playlist is empty.',
      play: (i) => this.music.play(pl.fav ? 'favorites' : 'playlists', pl.fav ? '' : pl.key, i),
    });
  }

  favRow(pl) {
    const row = el('div', rowCls());
    const on = !!(pl && pl.fav);
    if (on)
      row.classList.add('sel');
    row.appendChild(bidi('span', 't', FAVORITES));
    this.app.drag.target(row, {
      accept: (c) => !!c.drag && (c.drag.kind === 'tracks' || (c.drag.kind === 'rows' && c.drag.list !== FAV_LIST &&
        c.drag.track !== undefined)),
      drop: (c) => this.music.addInto({ favorites: true }, c.drag.kind === 'rows' ? { track: [c.drag.track] } : c.drag.src),
    });
    row.dataset.fk = 'favorites';
    row.onclick = () => this.pick({ pl: on ? null : { fav: true, writable: true } });
    row.ondblclick = () => this.music.play('favorites', '', 0);
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.music.play('favorites', '', 0)],
      ['Add to Now Playing', () => this.music.queue({ view: 'favorites' })],
    ]);
    return keyed(row);
  }

  listRow(r, pl) {
    const row = el('div', rowCls());
    if (!r)
      return row;
    if (pl && pl.key === r.key)
      row.classList.add('sel');
    row.appendChild(bidi('span', 't', r.name));
    if (r.writable)
      this.app.drag.target(row, {
        accept: (c) => !!c.drag && (c.drag.kind === 'tracks' || (c.drag.kind === 'rows' && c.drag.list !== r.key &&
          c.drag.track !== undefined)),
        drop: (c) => this.music.addInto({ source: r.key }, c.drag.kind === 'rows' ? { track: [c.drag.track] } : c.drag.src),
      });
    row.dataset.fk = 'playlists\n' + r.key;
    row.onclick = () => this.pick({ pl: pl && pl.key === r.key ? null : { key: r.key, writable: !!r.writable } });
    row.ondblclick = () => this.music.play('playlists', r.key, 0);
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.music.play('playlists', r.key, 0)],
      ['Add to Now Playing', () => this.music.queue({ view: 'playlists', parent: r.key })],
      r.writable ? '-' : null,
      r.writable ? ['Rename', () => this.music.rename(r, (key) => this.renamed(r.key, key), () => this.libRev())] : null,
      r.writable ? ['Move to trash', () => this.music.dropList(r, this.libRev())] : null,
    ]);
    return keyed(row);
  }

  newList() {
    this.music.create(null, (key) => {
      this.made = null;
      const f = this.on() && this.feeds.find((x) => x.view === 'playlists' && !x.parent);
      if (f && f.p.rows.some((r) => r && r.key === key))
        this.pick({ pl: { key, writable: true } });
      else if (f)
        this.made = key;
    });
  }

  renamed(from, to) {
    const a = this.args();
    if (this.on() && a.pl && a.pl.key === from)
      this.pick({ pl: { key: to, writable: true } });
  }

  table(host, songs, x, o) {
    if (PHONE) {
      this.count(songs, x, 'songs', '');
      const list = this.attach(songs, vlist(host, {
        ...this.pane({ y: Y0, h: H, line: true }), cls: 'side', row: (i) => this.song(songs, songs.p.get(i), i, true),
      }));
      this.blank(songs, list, o.empty);
      return;
    }
    const w = Math.min(PL_W, W - 67 - x);
    const over = tableScroll(x, PL_W, W) > 0;
    const end = over ? Y1 - HBAR : Y1;
    const clip = el('div', 'hclip');
    place(clip, x, 160, w, end - 160);
    const pan = el('div', 'hpan');
    place(pan, -x, -160);
    clip.appendChild(pan);
    const hd = el('div', 'shead f-caps8');
    for (const [label, at] of PL_HEADS)
      hd.appendChild(place(el('span', 'h', label), x + at));
    const hf = el('i', 'hicon hfav songs');
    hf.appendChild(icon('heart'));
    place(hf, x + 510);
    add(pan, hd, hf);
    for (const at of PL_LINES)
      divider(pan, x + at, Y0, end, 'col');
    const empty = el('div', 'empty f-z10', o.empty);
    const list = this.attach(songs, vlist(host, {
      x, y: Y0, w, h: end - Y0, bar: 947 + D, line: true, inner: PL_W, hbar: over ? { y: Y1 - 10, x1: 944 + D } : null,
      cls: 'plsongs',
      row: (i) => {
        const r = songs.p.get(i);
        const row = el('div', 'lrow f-sb10');
        if (!r)
          return row;
        if (this.music.playing(r))
          row.classList.add('playing');
        if (songs.sel === i)
          row.classList.add('sel');
        this.grey(row, r);
        for (const [cls, v] of [['p1', String(i + 1)], ['p2', r.name], ['p3', r.artist || ''], ['p4', r.album || ''],
          ['p5', r.durationMs ? clock(r.durationMs) : '']])
          row.appendChild(bidi('span', 'c ' + cls, v));
        const h = this.heart(r);
        h.classList.add('p6');
        row.appendChild(h);
        row.onclick = () => {
          songs.sel = i;
          songs.list.repaint();
        };
        row.ondblclick = () => o.play(i);
        if (songs.writable)
          this.app.drag.rows(row, o.list, i, r.name, (a, b) => this.reorder(songs, a, b), r.first);
        else
          this.draggable(row, { track: [r.first] }, r.name);
        row.oncontextmenu = (e) => {
          songs.sel = i;
          songs.list.repaint();
          this.app.menu.open(e, this.items(songs, r, i));
        };
        return keyed(row);
      },
    }));
    this.blank(songs, list, o.empty, empty);
    list.addEventListener('scroll', () => place(pan, -x - list.scrollLeft));
    host.appendChild(clip);
  }

  blank(f, list, text, made) {
    const empty = made || el('div', 'empty f-z10', text);
    const blank = () => {
      if (f.p.total === 0)
        list.appendChild(empty);
      else
        empty.remove();
    };
    f.ears.push(blank);
    blank();
  }

  folders(host, args) {
    const dir = args.folder || '';
    const kids = this.feed('folders', dir, (rows) => flat(rows).filter((it) => it.r.codec === undefined));
    kids.extra = dir ? 1 : 0;
    const h = head(host, 57, 165, null, 'folders', dir.split('/').join(' > '));
    h.classList.add('clip');
    place(h, null, null, PHONE ? W - 77 : 189 + S1);
    const count = () => {
      if (!kids.ready)
        return;
      const n = kids.items.length;
      h.firstChild.textContent = n + ' ' + (n === 1 ? 'folder' : 'folders');
    };
    kids.ears.push(count);
    count();
    if (PHONE) {
      this.tree(host, kids, dir);
      return;
    }
    this.attach(kids, vlist(host, {
      x: 31, y: Y0, w: 215 + S1, h: H, bar: 249 + S1, cls: 'names',
      row: (i) => (dir && i === 0 ? this.upRow(dir) : this.folderRow(kids.items[i - kids.extra])),
    }));
    divider(host, 259 + S1, Y0, Y1);
    this.table(host, this.feed('folderTracks', dir), 274 + S1, {
      empty: 'This folder is empty.', play: (i) => this.music.play('folderTracks', dir, i),
    });
  }

  tree(host, kids, dir) {
    const tracks = this.feed('folderTracks', dir);
    const list = vlist(host, {
      ...this.pane({ y: Y0, h: H, line: true }), cls: 'side',
      row: (i) => {
        const n = kids.count();
        if (i < n)
          return dir && i === 0 ? this.upRow(dir) : this.folderRow(kids.items[i - kids.extra]);
        return this.song(tracks, tracks.p.get(i - n), i - n, true);
      },
    });
    const resize = list.resize;
    list.resize = () => resize(kids.count() + tracks.count());
    kids.list = list;
    this.attach(tracks, list);
    const empty = el('div', 'empty f-z10', 'This folder is empty.');
    const blank = () => {
      if (kids.ready && kids.items.length === 0 && tracks.p.total === 0)
        list.appendChild(empty);
      else
        empty.remove();
    };
    kids.ears.push(blank);
    tracks.ears.push(blank);
    blank();
  }

  upRow(dir) {
    const row = el('div', rowCls());
    row.appendChild(el('span', 't', '..'));
    row.dataset.fk = 'folders\n..';
    const up = dir.slice(0, Math.max(0, dir.lastIndexOf('/')));
    row.onclick = () => this.app.shell.go('collection', { view: 'folders', folder: up });
    return keyed(row);
  }

  folderRow(it) {
    const row = el('div', rowCls());
    const r = it && it.r;
    if (!r)
      return row;
    row.appendChild(bidi('span', 't', r.name));
    row.dataset.fk = 'folders\n' + r.key;
    row.onclick = () => this.app.shell.go('collection', { view: 'folders', folder: r.key });
    row.ondblclick = () => this.music.play('folderTracks', r.key, 0);
    this.draggable(row, { view: 'folderTracks', parent: r.key }, r.name);
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.music.play('folderTracks', r.key, 0)],
      ['Add to Now Playing', () => this.music.queue({ view: 'folderTracks', parent: r.key })],
      this.lists() ? ['Add to playlist', () => this.music.addTo({ view: 'folderTracks', parent: r.key })] : null,
    ]);
    return keyed(row);
  }

  watch(f) {
    if (f.view !== 'songs' || f.parent)
      return;
    f.ears.push(() => {
      const n = f.total();
      if (n === 0 && !f.p.error)
        this.bareLib();
      else if (n > 0 && this.bare) {
        this.bare = false;
        this.app.shell.drawPivots();
      }
    });
  }

  bareLib() {
    const host = this.host;
    if (!this.on() || this.bareHost === host)
      return;
    this.bareHost = host;
    clear(host);
    host.appendChild(this.app.device.upnote());
    const note = add(el('div', 'enote f-z12'), el('div', '', 'Connect the device by USB to copy music to its card'),
      card.on(this.app) ? el('div', '', 'or use upload files above') : null);
    host.appendChild(add(el('div', 'emptycoll'), el('div', 'eh f-uc26', 'you have no music in your collection'), note));
    if (!this.bare) {
      this.bare = true;
      this.app.shell.drawPivots();
    }
  }

  empty(host) {
    if (!this.on())
      return;
    this.emptied = host;
    clear(host);
    this.act(host, 'you have no playlists in your collection', 'new playlist', () => this.newList());
  }

  act(host, text, label, fn) {
    const make = el('div', 'enote f-z12 act', label);
    make.tabIndex = 0;
    make.setAttribute('role', 'button');
    make.onclick = fn;
    make.onkeydown = (ev) => {
      if (ev.key === 'Enter' || ev.key === ' ') {
        ev.preventDefault();
        fn();
      }
    };
    host.appendChild(add(el('div', 'emptycoll'), el('div', 'eh f-uc26', text), make));
  }

  airMoved(was) {
    if (!this.on())
      return;
    const s = this.app.stations;
    if (this.args().view !== 'radio') {
      if (was.shown !== s.shown)
        this.app.shell.drawPivots();
      return;
    }
    if (was.shown !== s.shown || !this.air || !s.rows.length) {
      this.reload();
      return;
    }
    const had = document.activeElement;
    const key = had && this.air.contains(had) ? had.dataset.fk : undefined;
    this.air.resize(s.rows.length);
    const again = key && [...this.air.querySelectorAll('[data-fk]')].find((x) => x.dataset.fk === key);
    if (again)
      again.focus();
  }

  radio(host) {
    const s = this.app.stations;
    if (!s.rows.length) {
      if (s.rev !== undefined)
        this.act(host, 'you have no stations in your collection', 'add station', () => s.add());
      return;
    }
    const make = el('button', 'btn f-b7 press newpl', 'add station');
    make.onclick = () => s.add();
    host.appendChild(make);
    if (PHONE) {
      this.air = vlist(host, {
        ...this.pane({ y: Y0, h: H - make.offsetHeight - LIST_GAP }), cls: 'side', count: s.rows.length,
        row: (i) => this.airRow(s.rows[i], 0),
      });
      return;
    }
    const hd = el('div', 'shead f-caps8');
    for (const [label, x] of AIR_HEADS)
      hd.appendChild(place(el('span', 'h', label), x));
    host.appendChild(hd);
    const w = Math.min(SONGS_W, W - 98);
    this.air = vlist(host, {
      x: 31, y: Y0, w, h: TY1 - Y0, bar: 947 + D, barEnd: TY1 - 11, cls: 'songs', count: s.rows.length,
      row: (i) => this.airRow(s.rows[i], Math.max(0, w - AIR_X - AIR_END)),
    });
  }

  airRow(r, wide) {
    const row = el('div', PHONE ? 'lrow' : 'lrow f-sb10');
    if (!r)
      return row;
    const s = this.app.stations;
    const now = r.id === s.playing;
    if (now)
      row.classList.add('playing');
    if (this.airSel === r.id)
      row.classList.add('sel');
    if (PHONE)
      row.appendChild(pair(r.name, now && s.line ? s.line : r.address));
    else
      add(row, bidi('span', 'c c1', r.name), bidi('span', 'c c2', now ? s.line : ''),
        place(bidi('span', 'c c3', r.address), null, null, wide));
    row.dataset.fk = 'radio\n' + r.id;
    const pick = () => {
      this.airSel = r.id;
      this.air.repaint();
    };
    row.onclick = pick;
    row.ondblclick = () => s.play(r);
    row.oncontextmenu = (e) => {
      pick();
      this.app.menu.open(e, [
        ['Play', () => s.play(r)],
        r.readOnly ? null : ['Edit', () => s.change(r)],
        r.readOnly ? null : ['Delete', () => s.remove(r)],
      ]);
    };
    return keyed(row);
  }
}
