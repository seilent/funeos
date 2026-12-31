import { Pages, revs } from './lib.js';
import { Art, itemKey } from './art.js';
import { Photos } from './photo.js';
import { Tags } from './tags.js';
import { utf8 } from './bytes.js';
import { el, add, place } from './ui/dom.js';
import { ROW, scrollbar } from './ui/list.js';
import { MAX, windowFrom, originsOf } from './player.js';

export const FAVORITES = 'Favorites';
export const HEARTS = {
  none: { next: 'favorite', act: 'Favorite' },
  favorite: { next: 'disliked', act: 'Dislike' },
  disliked: { next: 'none', act: 'Remove dislike' },
};
const NAME_MAX = 64;
const NOTE_MS = 10000;

const LABELS = new Map([['album', 'Album:'], ['genre', 'Genre:'], ['year', 'Release year:'], ['format', 'Media type:'],
  ['rate', 'Sample rate:'], ['dsd', 'DSD rate:'], ['bits', 'Bit depth:'], ['channels', 'Channels:'], ['bitrate', 'Bit rate:'],
  ['duration', 'Length:'], ['size', 'File size:'], ['path', 'Location:']]);
const UNITS = new Map([['kb', 'KB'], ['mb', 'MB'], ['gb', 'GB']]);
const FORMATS = new Map([['flac', 'FLAC'], ['alac', 'ALAC'], ['mp3', 'MP3'], ['aac', 'AAC'], ['wav', 'WAV'], ['ape', 'APE'],
  ['dsf', 'DSF'], ['dff', 'DFF'], ['vorbis', 'Vorbis'], ['opus', 'Opus'], ['wavpack', 'WavPack'], ['aiff', 'AIFF'], ['caf', 'CAF']]);
const group = (n) => n.replace(/\B(?=(\d{3})+$)/g, ',');
const VALUES = new Map([
  ['size', (v) => {
    const m = /^(\d+)(\.\d+)? (kb|mb|gb)$/.exec(v);
    return m ? group(m[1]) + (m[2] || '') + ' ' + UNITS.get(m[3]) : v;
  }],
  ['format', (v) => FORMATS.get(v) || v],
  ['bitrate', (v) => {
    const m = /^(\d+) kbps$/.exec(v);
    return m ? group(m[1]) + ' Kbps' : v;
  }],
]);

export class Music {
  constructor(app) {
    this.app = app;
    this.art = new Art(app);
    this.photos = new Photos(app);
    this.tags = new Tags(app, this);
    this.heartLists = [];
    this.favs = new Set();
    this.dislikes = new Set();
    this.ears = new Map();
    this.snap = undefined;
    this.lib = undefined;
    this.item = undefined;
    app.on('STATE', (s) => this.state(s));
    app.on('lost', () => this.reset());
  }

  on(name, fn) {
    if (!this.ears.has(name))
      this.ears.set(name, new Set());
    this.ears.get(name).add(fn);
    return () => this.ears.get(name).delete(fn);
  }

  emit(name) {
    for (const fn of this.ears.get(name) || [])
      fn();
  }

  reset() {
    this.snap = undefined;
    this.lib = undefined;
    this.item = undefined;
    this.qp = undefined;
    this.queueRev = undefined;
    this.art.forget();
    this.photos.forget();
    this.heartLists.forEach((p) => p.drop());
    this.heartLists = [];
    this.favs = new Set();
    this.dislikes = new Set();
  }

  state(s) {
    if (s.snapRev !== this.snap) {
      const first = this.snap === undefined;
      this.snap = s.snapRev;
      if (!first)
        this.emit('snap');
    }
    if (s.libRev !== this.lib) {
      const first = this.lib === undefined;
      this.lib = s.libRev;
      this.loadHearts();
      if (!first)
        this.emit('lib');
    }
    if (itemKey(s) !== this.item) {
      this.item = itemKey(s);
      this.emit('track');
    }
    if (s.qpRev !== this.qp) {
      this.qp = s.qpRev;
      this.emit('qp');
    }
    if (s.queueRev !== this.queueRev) {
      this.queueRev = s.queueRev;
      this.emit('queue');
    }
  }

  async loadHearts() {
    this.heartLists.forEach((p) => p.drop());
    const lists = ['favorites', 'disliked'].map((v) => new Pages(this.app, v));
    this.heartLists = lists;
    const rows = await Promise.all(lists.map((p) => p.all()));
    if (lists.some((p) => p.gone || p.stale || p.error))
      return;
    [this.favs, this.dislikes] = rows.map((l) => new Set(l.filter(Boolean).map((r) => String(r.first))));
    this.emit('favs');
  }

  playing(row) {
    return !!row && row.first !== undefined && row.first === this.app.view().track;
  }

  heart(id) {
    const k = String(id);
    return this.favs.has(k) ? 'favorite' : this.dislikes.has(k) ? 'disliked' : 'none';
  }

  shownHeart(v) {
    if (v.browser)
      return v.track === undefined ? 'none' : this.heart(v.track);
    return v.heart || (v.favorite ? 'favorite' : 'none');
  }

  fail(what) {
    return (e) => this.app.fail(what, e);
  }

  off(r) {
    return this.app.browser() && this.app.player.blocked(r);
  }

  held(what) {
    if (this.app.flipping)
      this.app.fail(what, { why: 'switching to ' + (this.app.flipping === 'browser' ? 'this browser' : 'the device') });
    return !!this.app.flipping;
  }

  device(what, name, body) {
    return this.app.request(name, body).then(() => {}, (e) => {
      if (e.why !== 'a newer play')
        this.app.fail(what, e);
    });
  }

  play(view, parent, start) {
    if (this.held('play'))
      return Promise.resolve();
    if (this.app.browser())
      return this.app.player.playView(view, parent, start).catch(this.fail('play in browser'));
    return this.device('play on the device', 'PLAY',
      Object.assign({ view, start: start || 0 }, parent ? { parent } : {}, revs(this.app, view)));
  }

  playChapter(key, start) {
    if (this.held('play'))
      return Promise.resolve();
    if (this.app.browser())
      return this.app.player.playBook(key, start).catch(this.fail('play in browser'));
    return this.device('play on the device', 'PLAY',
      Object.assign({ view: 'albumTracks', parent: key, start, fromStart: true }, revs(this.app, 'albumTracks')));
  }

  playTracks(ids, start, rows) {
    if (this.held('play'))
      return Promise.resolve();
    if (this.app.browser()) {
      this.app.player.playRows(rows || ids.map((id) => ({ first: id, name: '' })), start || 0);
      return Promise.resolve();
    }
    const at = start || 0;
    const from = windowFrom(at, ids.length);
    const list = rows && rows.length === ids.length ? rows.slice(from, from + MAX) : [];
    return this.device('play on the device', 'PLAY', Object.assign({ track: ids.slice(from, from + MAX),
      start: at - from, dropMissing: true }, list.length ? originsOf(list) : {}));
  }

  queue(src, rows) {
    if (this.held('add to now playing'))
      return Promise.resolve();
    if (!this.app.browser()) {
      const body = src.view ? Object.assign({ cmd: 'add', view: src.view }, src.parent ? { parent: src.parent } : {},
        revs(this.app, src.view)) : { cmd: 'add', track: src.track.slice(0, MAX) };
      return this.device('add to now playing', 'QUEUE_OP', body);
    }
    if (src.view)
      return this.app.player.addView(src.view, src.parent).catch(this.fail('add to now playing'));
    this.app.player.add(rows || src.track.map((id) => ({ first: id, name: '' })));
    return Promise.resolve();
  }

  playNext(rows) {
    if (this.held('play next'))
      return Promise.resolve();
    if (this.app.browser()) {
      this.app.player.playNext(rows);
      return Promise.resolve();
    }
    return this.device('play next', 'QUEUE_OP', { cmd: 'playNext', track: rows.map((r) => r.first),
      rev: (this.app.state || {}).queueRev });
  }

  playQueue(i) {
    if (this.held('play'))
      return Promise.resolve();
    if (this.app.browser())
      return this.app.player.go(Math.max(0, i));
    return this.app.move(() => this.app.player.sendQueue(Math.max(0, i)), 'play on the device');
  }

  toggle(id, from = this.heart(id)) {
    const { next: heart, act } = HEARTS[from];
    return this.app.request('ACTION', { cmd: 'heart', track: id, heart }).catch(this.fail(act.toLowerCase()));
  }

  trash(row, album) {
    const h = this.app.hello || {};
    const body = album ? { album: row.first, count: row.count } : { track: row.first };
    Object.assign(body, { snapRev: this.snap, bootId: h.bootId });
    return this.app.request('LIB_DELETE', body).then((r) => {
      if (r.failed)
        this.app.fail('move to trash', { why: r.failed + (r.failed === 1 ? ' song' : ' songs') + ' not moved' });
    }, this.fail('move to trash'));
  }

  pin(kind, key, on) {
    const body = { kind, key, on };
    if (this.snap !== undefined)
      body.snapRev = this.snap;
    return this.app.request('QP_PIN', body).catch(this.fail('pin to quickplay'));
  }

  async props(id) {
    let r;
    try {
      r = await this.app.request('TRACK_INFO', { track: id, snapRev: this.snap });
    } catch (e) {
      this.app.fail('properties', e);
      return;
    }
    this.app.shell.dialog((box, close) => {
      const keys = r.key || [];
      const rows = el('div', 'props' + (keys.length ? ' keyed' : ''));
      (r.line || []).forEach((line, i) => {
        const label = LABELS.get(keys[i]);
        const shown = VALUES.get(keys[i]);
        if (label)
          add(rows, el('div', 'k f-sb8', label), el('div', 'f-sb10', shown ? shown(line) : line));
        else
          rows.appendChild(el('div', keys.length ? 'wide f-sb10' : 'f-sb10', line));
      });
      const ok = el('button', 'btn big f-b8 press dflt', 'ok');
      ok.onclick = close;
      add(box, el('div', 'head f-uc21', 'properties'), rows, add(el('div', 'btns'), ok));
      scrollbar(box, rows, { beside: 0, step: ROW });
      ok.focus();
    });
  }

  addInto(target, src) {
    const extra = src.view ? revs(this.app, src.view) : {};
    return this.put(Object.assign({ op: 'add' }, target, src, extra));
  }

  put(body) {
    return this.app.request('PL_EDIT', body).then((r) => {
      if (r)
        this.say(r.added ? '' : 'already in ' + (body.favorites ? FAVORITES : r.name));
      return r;
    }, this.fail('add to playlist'));
  }

  say(text) {
    this.app.shell.say('playlist', text);
    clearTimeout(this.sayT);
    this.sayT = setTimeout(() => this.app.shell.say('playlist', ''), NOTE_MS);
  }

  named(head, value, fn, opt = {}) {
    this.app.shell.dialog((box, close) => {
      const input = el('input', 'edit');
      input.value = value;
      place(input, null, null, 270);
      const err = el('div', 'err f-sb10');
      const long = () => utf8(input.value.trim()).length > NAME_MAX;
      input.oninput = () => {
        err.textContent = long() ? 'name too long' : '';
      };
      let busy = false;
      const ok = el('button', 'btn big f-b8 press', 'ok');
      ok.onclick = async () => {
        const v = input.value.trim();
        if (busy || (!v && !opt.blank) || long())
          return;
        busy = true;
        try {
          await fn(v);
          close();
        } catch (e) {
          err.textContent = this.app.why(e);
        }
        busy = false;
      };
      const no = el('button', 'btn big f-b8 press', 'cancel');
      no.onclick = () => {
        close();
        if (opt.gone)
          opt.gone();
      };
      input.onkeydown = (e) => {
        if (e.key === 'Enter')
          ok.click();
      };
      add(box, el('div', 'head f-uc21', head), input, err, add(el('div', 'btns'), ok, no));
      input.focus();
    }, opt.gone);
  }

  create(src, done) {
    let made = null;
    let flying = false;
    let shut = false;
    const told = () => {
      if (made && src)
        this.say('added to ' + made.name);
      if (made && done && made.source)
        done(made.source);
    };
    this.named('new playlist', '', async (name) => {
      flying = true;
      try {
        if (!made) {
          const extra = src && src.view ? revs(this.app, src.view) : {};
          const base = this.lib;
          const r = await this.app.request('PL_EDIT', Object.assign({ op: 'create' }, src, extra));
          made = { source: r.source || '', name: r.name || '', rev: r.libRev, base };
        }
        if (name && name !== made.name && made.source) {
          const rev = made.rev !== undefined && made.base === this.lib ? made.rev : this.lib;
          const r = await this.app.request('PL_EDIT', { op: 'rename', source: made.source, name, libRev: rev });
          made.name = name;
          made.source = r.source || made.source;
        }
      } catch (e) {
        if (shut)
          told();
        throw e;
      } finally {
        flying = false;
      }
      told();
    }, { blank: true, gone: () => (flying ? (shut = true) : told()) });
  }

  rename(r, moved, rev) {
    this.named('rename', r.name || '', async (name) => {
      if (name === r.name)
        return;
      const rep = await this.app.request('PL_EDIT', { op: 'rename', source: r.key, name, libRev: rev() });
      if (moved && rep.source)
        moved(rep.source);
    });
  }

  dropList(r, rev) {
    const h = this.app.hello || {};
    return this.app.request('PL_EDIT', { op: 'drop', source: r.key, libRev: rev, bootId: h.bootId })
      .catch(this.fail('move to trash'));
  }

  addTo(src) {
    const lists = new Pages(this.app, 'playlists');
    this.app.shell.dialog((box, close) => {
      const pick = el('div', 'picks');
      const shut = () => {
        lists.drop();
        close();
      };
      const send = (body) => {
        shut();
        const extra = src.view ? revs(this.app, src.view) : {};
        this.put(Object.assign(body, src, extra));
      };
      const fav = el('button', 'pick f-sb10', FAVORITES);
      fav.onclick = () => send({ op: 'add', favorites: true });
      const make = el('button', 'pick f-sb10', 'new playlist');
      make.onclick = () => {
        shut();
        this.create(src);
      };
      add(pick, fav, make);
      let seen = 0;
      lists.on(() => {
        if (lists.gone)
          return;
        while (lists.rows[seen] !== undefined) {
          const r = lists.rows[seen++];
          if (!r || !r.writable)
            continue;
          const b = el('button', 'pick f-sb10', r.name);
          b.onclick = () => send({ op: 'add', source: r.key });
          pick.insertBefore(b, make);
        }
        if (lists.error)
          this.app.fail('add to playlist', lists.error);
      });
      const no = el('button', 'btn big f-b8 press', 'cancel');
      no.onclick = shut;
      add(box, el('div', 'head f-uc21', 'add to playlist'), pick, add(el('div', 'btns'), no));
      scrollbar(box, pick, { beside: 0, step: ROW });
      make.focus();
    }, () => lists.drop());
    lists.all();
  }
}
