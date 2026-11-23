import { Pages, revs } from './lib.js';
import { Art } from './art.js';
import { el, add } from './ui/dom.js';
import { ROW, scrollbar } from './ui/list.js';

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
    this.favs = new Set();
    this.ears = new Map();
    this.snap = undefined;
    this.lib = undefined;
    this.track = undefined;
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
    this.track = undefined;
    this.qp = undefined;
    this.queueRev = undefined;
    this.art.forget();
    if (this.favList)
      this.favList.drop();
    this.favList = null;
    this.favs = new Set();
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
      this.loadFavs();
      if (!first)
        this.emit('lib');
    }
    if (s.track !== this.track) {
      this.track = s.track;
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

  async loadFavs() {
    if (this.favList)
      this.favList.drop();
    const p = new Pages(this.app, 'favorites');
    this.favList = p;
    const rows = await p.all();
    if (p.gone || p.stale || p.error)
      return;
    this.favs = new Set(rows.filter(Boolean).map((r) => String(r.first)));
    this.emit('favs');
  }

  playing(row) {
    return !!row && row.first !== undefined && row.first === this.app.view().track;
  }

  fav(id) {
    return this.favs.has(String(id));
  }

  fail(what) {
    return (e) => this.app.fail(what, e);
  }

  play(view, parent, start) {
    return this.app.player.playView(view, parent, start).catch(this.fail('play in browser'));
  }

  playTracks(ids, start, rows) {
    this.app.player.playRows(rows || ids.map((id) => ({ first: id, name: '' })), start || 0);
    return Promise.resolve();
  }

  queue(src, rows) {
    if (src.view)
      return this.app.player.addView(src.view, src.parent).catch(this.fail('add to now playing'));
    this.app.player.add(rows || src.track.map((id) => ({ first: id, name: '' })));
    return Promise.resolve();
  }

  toggle(id) {
    return this.app.request('ACTION', { cmd: 'favorite', track: id }).catch(this.fail('favorite'));
  }

  trash(row, album) {
    const h = this.app.hello || {};
    const body = album ? { album: row.first, count: row.count } : { track: row.first };
    Object.assign(body, { snapRev: this.snap, bootId: h.bootId });
    return this.app.request('LIB_DELETE', body).then((r) => {
      if (r.failed)
        this.app.fail('move to trash', { why: r.failed + ' not moved' });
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
      const ok = el('button', 'btn big f-b7 press dflt', 'ok');
      ok.onclick = close;
      add(box, el('div', 'head f-uc21', 'properties'), rows, add(el('div', 'btns'), ok));
      scrollbar(box, rows, { beside: 0, step: ROW });
      ok.focus();
    });
  }

  addInto(list, src) {
    const extra = src.view ? revs(this.app, src.view) : {};
    return this.app.request('PL_EDIT', Object.assign({ op: 'add', source: list }, src, extra)).catch(this.fail('add to playlist'));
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
        this.app.request('PL_EDIT', Object.assign(body, src, extra)).catch(this.fail('add to playlist'));
      };
      const make = el('button', 'pick f-sb10', 'new playlist');
      make.onclick = () => send({ op: 'create' });
      pick.appendChild(make);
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
      const no = el('button', 'btn big f-b7 press', 'cancel');
      no.onclick = shut;
      add(box, el('div', 'head f-uc21', 'add to playlist'), pick, add(el('div', 'btns'), no));
      scrollbar(box, pick, { beside: 0, step: ROW });
      make.focus();
    }, () => lists.drop());
    lists.all();
  }
}
