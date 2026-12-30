import { Pages } from './lib.js';
import { utf8 } from './bytes.js';
import { el, add, clear, noart } from './ui/dom.js';
import { scrollbar } from './ui/list.js';

const ART = 91;
const ROW = 32;
const AT_ONCE = 4;
const MOST = 500;
const TEXT = 1024;
const NEAR_MS = 8000;
const SURE_MS = 2000;
const NAMES = ['title', 'artist', 'album', 'albumArtist', 'genre', 'date', 'trackNo', 'trackCount', 'discNo', 'discCount'];
const PAIRS = [['trackNo', 'trackCount'], ['discNo', 'discCount']];
const WHY = [['playing', 'playing now'], ['battery', 'low battery'], ['full', 'card full'], ['noPlace', 'not supported'],
  ['changed', 'file changed'], ['failed', 'failed']];

const year = (v) => (v || '').slice(0, 4);
const shown = (s, n) => n === 'date' ? year(s.date) : s[n] || '';
const songs = (n) => n + (n === 1 ? ' song' : ' songs');
const apart = (hit, own) => {
  const s = hit && own ? Math.round(Math.abs(hit - own) / 1000) : -1;
  return s < 0 ? '' : s ? s + (hit > own ? ' s longer' : ' s shorter') : 'same length';
};
const saving = (b) => (b && b.of > 1 ? 'saving ' + Math.min((b.at || 0) + 1, b.of) + ' of ' + b.of : 'saving');
const home = (e) => {
  e.currentTarget.scrollLeft = 0;
};

export class Tags {
  constructor(app, music) {
    this.app = app;
    this.music = music;
    this.form = null;
    this.busy = null;
    this.unknown = false;
    app.on('TAG_STATE', (b) => this.state(b));
    app.on('lost', () => this.lost());
    app.on('authed', () => {
      if (this.form && !document.contains(this.form.box))
        this.form = null;
      if (this.unknown)
        this.app.fail('edit tags', { why: 'connection lost while saving' });
      this.unknown = false;
    });
  }

  song(id, ms) {
    return this.fill(this.begin(), [id], false, id, [ms]);
  }

  async album(r) {
    const f = this.begin();
    const p = new Pages(this.app, 'albumTracks', r.key).pin();
    const rows = (await p.all()).filter(Boolean);
    if (this.form !== f)
      return;
    if (p.stale || p.error || rows.length > MOST) {
      this.end();
      this.app.fail('edit tags', p.error || { why: p.stale ? 'library changed' : 'too many songs' });
      return;
    }
    this.fill(f, rows.map((x) => x.first), true, rows.length ? rows[0].first : r.first, rows.map((x) => x.durationMs));
  }

  begin() {
    const f = { songs: [], now: {}, titles: new Map(), step: 'loading' };
    this.form = f;
    this.draw(f);
    return f;
  }

  async fill(f, ids, album, art, ms) {
    f.album = album;
    f.art = art;
    const got = new Array(ids.length);
    let at = 0;
    let error = null;
    const take = async () => {
      while (at < ids.length && this.form === f && !error) {
        const i = at++;
        try {
          const r = await this.app.request('TAG_GET', { track: ids[i], snapRev: this.music.snap });
          got[i] = Object.assign({}, r, { id: ids[i], ms: ms[i] });
        } catch (e) {
          if (!album || e.why !== 'not read')
            error = e;
        }
      }
    };
    await Promise.all(Array.from({ length: Math.min(AT_ONCE, ids.length) }, take));
    if (this.form !== f)
      return;
    f.songs = got.filter((s) => s && s.can);
    f.left = ids.length - f.songs.length;
    if (error || !f.songs.length) {
      this.end();
      this.app.fail('edit tags', error || { why: 'not supported' });
      return;
    }
    f.was = {};
    f.mixed = new Set();
    for (const n of NAMES) {
      const v = shown(f.songs[0], n);
      if (f.songs.every((s) => shown(s, n) === v))
        f.was[n] = v;
      else
        f.mixed.add(n);
    }
    f.step = 'form';
    this.draw(f);
  }

  end() {
    if (this.form)
      this.form.tok = null;
    this.form = null;
    if (this.close)
      this.close();
    this.close = null;
  }

  lost() {
    const f = this.form;
    const b = this.busy;
    this.app.shell.say('tags', '');
    if (b && b.sent) {
      this.busy = null;
      this.unknown = true;
    }
    if (f && (f === b && b.sent || f.step === 'loading' || !this.app.remembered))
      this.end();
  }

  dirty(f) {
    return Object.keys(f.now).length > 0 || f.titles.size > 0;
  }

  put(f, name, v) {
    const was = f.was[name] || '';
    if (v === was)
      delete f.now[name];
    else
      f.now[name] = v;
    return was;
  }

  set(f, name, v, input) {
    const was = this.put(f, name, v);
    input.classList.toggle('ch', v !== was);
    this.touch(f);
  }

  touch(f) {
    f.save.disabled = !this.dirty(f) || !this.fine(f);
    f.err.textContent = this.long(f) ? 'text too long' : f.why || '';
  }

  long(f) {
    return [...Object.values(f.now), ...f.titles.values()].some((v) => utf8(v).length > TEXT);
  }

  fine(f) {
    const num = (n) => f.now[n] === undefined || /^\d{0,4}$/.test(f.now[n]);
    if (this.long(f))
      return false;
    return (f.now.date === undefined || /^(\d{4})?$/.test(f.now.date)) && PAIRS.every(([a, b]) => num(a) && num(b));
  }

  input(f, name, cls) {
    const i = el('input', 'edit' + (cls ? ' ' + cls : ''));
    const was = f.was[name] || '';
    i.value = f.now[name] !== undefined ? f.now[name] : was;
    i.maxLength = name === 'date' || PAIRS.some((p) => p.includes(name)) ? 4 : 1000;
    i.setAttribute('aria-label', name);
    i.dir = 'auto';
    if (f.mixed.has(name))
      i.placeholder = 'mixed';
    i.classList.toggle('ch', f.now[name] !== undefined);
    i.oninput = () => this.set(f, name, i.value.trim(), i);
    i.onblur = home;
    i.onkeydown = (e) => {
      if (e.key === 'Enter' && !e.isComposing && e.keyCode !== 229 && !f.save.disabled)
        this.save(f);
    };
    return i;
  }

  field(f, label, name, w) {
    const l = add(el('label', 'tag'), el('span', 'f-caps8', label), this.input(f, name));
    if (w)
      l.style.width = w + 'px';
    return l;
  }

  pair(f, label, a, b) {
    return add(el('div', 'tag two'), el('span', 'f-caps8', label),
      add(el('span', 'f-sb10 of'), this.input(f, a), document.createTextNode('of'), this.input(f, b)));
  }

  cover(f) {
    const box = noart(el('div', 'cv'));
    this.music.art.get(f.art, ART).then((url) => {
      if (!url)
        return;
      const img = el('img');
      img.alt = '';
      img.src = url;
      clear(box).appendChild(img);
    });
    return box;
  }

  titles(f) {
    const list = el('div', 'xl');
    for (const s of f.songs) {
      const row = el('div', 'xr f-sb10');
      const i = el('input', 'edit');
      const was = s.title || '';
      i.value = f.titles.has(s.id) ? f.titles.get(s.id) : was;
      i.maxLength = 1000;
      i.dir = 'auto';
      i.setAttribute('aria-label', 'title');
      i.classList.toggle('ch', f.titles.has(s.id));
      i.onblur = home;
      i.oninput = () => {
        const v = i.value.trim();
        if (v === was)
          f.titles.delete(s.id);
        else
          f.titles.set(s.id, v);
        i.classList.toggle('ch', v !== was);
        this.touch(f);
      };
      add(list, add(row, el('span', 'n', s.trackNo || ''), i));
    }
    const box = add(el('div', 'xt'), list);
    scrollbar(box, list, { beside: 0, step: ROW });
    return [add(el('div', 'xh f-caps8'), el('span', 'n', 'track'), el('span', '', 'title')), box];
  }

  query(f) {
    const v = (n) => f.now[n] !== undefined ? f.now[n] : f.was[n] || '';
    const q = { artist: (f.album && v('albumArtist')) || v('artist'), albumTitle: v('album') };
    if (f.album)
      return Object.assign(q, { album: true, songs: f.songs.length + f.left });
    return Object.assign(q, { title: v('title') }, f.songs[0].ms ? { ms: f.songs[0].ms } : {});
  }

  async look(f) {
    const mark = {};
    f.mark = mark;
    f.step = 'look';
    f.hits = null;
    f.line = 'loading';
    f.again = false;
    f.wait = true;
    this.draw(f);
    let hits = null;
    let error = null;
    try {
      hits = (await this.app.request('TAG_FIND', this.query(f))).row || [];
    } catch (e) {
      error = e;
    }
    if (this.form !== f || f.mark !== mark)
      return;
    f.wait = false;
    f.hits = hits;
    f.line = error ? this.app.why(error) : 'nothing found';
    f.again = !!error;
    this.draw(f);
  }

  back(f) {
    if (f.wait)
      this.app.request('TAG_FIND', {}).catch(() => {});
    f.wait = false;
    f.mark = null;
    f.step = 'form';
    this.draw(f);
  }

  async pick(f, h) {
    const got = { album: h.album, albumArtist: h.albumArtist, date: year(h.date), trackCount: h.tracks, discCount: h.discs };
    if (!f.album)
      Object.assign(got, { title: h.title, artist: h.artist, trackNo: h.track, discNo: h.disc });
    const clears = f.album ? [] : [h.track && 'trackCount', h.disc && 'discCount'];
    let list = [];
    if (f.album && h.key) {
      const mark = {};
      f.mark = mark;
      f.hits = null;
      f.line = 'loading';
      f.again = false;
      f.wait = true;
      this.draw(f);
      try {
        for (let total = 1; list.length < total;) {
          const r = await this.app.request('TAG_SONGS', { key: h.key, offset: list.length });
          if (this.form !== f || f.mark !== mark)
            return;
          total = r.total || 0;
          if (!(r.row || []).length)
            break;
          list = list.concat(r.row);
        }
      } catch (e) {
        if (this.form !== f || f.mark !== mark)
          return;
        f.wait = false;
        f.line = this.app.why(e);
        f.again = true;
        this.draw(f);
        return;
      }
      f.wait = false;
    }
    for (const [n, v] of Object.entries(got))
      if (v || clears.includes(n))
        this.put(f, n, v || '');
    for (const [s, x] of this.pairs(f, list)) {
      if (x.title === (s.title || ''))
        f.titles.delete(s.id);
      else if (x.title)
        f.titles.set(s.id, x.title);
    }
    this.back(f);
  }

  pairs(f, list) {
    const out = [];
    const left = new Set(list);
    const off = (s, x) => s.ms && x.ms ? Math.abs(s.ms - x.ms) : 0;
    const rest = [];
    for (const s of f.songs) {
      const x = list.find((y) => left.has(y) && y.track === Number(s.trackNo || 0) && (y.disc || 1) === Number(s.discNo || 1));
      if (x && off(s, x) <= NEAR_MS) {
        left.delete(x);
        out.push([s, x]);
      } else {
        rest.push(s);
      }
    }
    for (const s of rest) {
      const near = s.ms ? [...left].filter((x) => x.ms && off(s, x) <= SURE_MS) : [];
      if (near.length === 1) {
        left.delete(near[0]);
        out.push([s, near[0]]);
      }
    }
    return out;
  }

  results(f) {
    const box = el('div', 'picks res');
    for (const h of f.hits) {
      const from = f.album ? year(h.date) : [h.album, year(h.date)].filter(Boolean).join(', ');
      const b = add(el('button', 'pick'), el('span', 'f-sb9 a', f.album ? h.album : h.title),
        el('span', 'f-sb9 d', f.album ? h.songs ? songs(h.songs) : '' : apart(h.ms, f.songs[0].ms)),
        el('span', 'f-sb9 b', f.album ? h.albumArtist : h.artist), el('span', 'f-sb9 b', from));
      b.onclick = () => this.pick(f, h);
      box.appendChild(b);
    }
    return box;
  }

  drawLook(f, box) {
    const back = el('button', 'btn big f-b8 press', 'back');
    const btns = el('div', 'btns');
    back.onclick = () => this.back(f);
    if (f.again) {
      const again = el('button', 'btn big f-b8 press', 'try again');
      again.onclick = () => this.look(f);
      btns.appendChild(again);
    }
    add(box, el('div', 'head f-uc21', 'look up'));
    if (f.hits && f.hits.length) {
      const list = this.results(f);
      box.classList.add('lk');
      add(box, list, add(btns, back));
      scrollbar(box, list, { beside: 0, step: ROW });
      list.firstChild.focus();
      return;
    }
    add(box, el('div', 'txt f-sb10' + (f.wait ? ' wait' : ''), f.line), add(btns, back));
    back.focus();
  }

  body(f) {
    const left = el('div', 'tcol');
    const right = el('div', 'tcol');
    const nums = el('div', 'nums');
    if (f.album) {
      add(left, this.field(f, 'album', 'album'), this.field(f, 'album artist', 'albumArtist'));
      add(nums, this.field(f, 'year', 'date', 48), this.field(f, 'discs', 'discCount', 48),
        this.field(f, 'tracks', 'trackCount', 48));
      add(right, this.field(f, 'genre', 'genre'), nums);
    } else {
      add(nums, this.field(f, 'year', 'date', 44), this.pair(f, 'disc', 'discNo', 'discCount'),
        this.pair(f, 'track', 'trackNo', 'trackCount'));
      add(left, this.field(f, 'title', 'title'), this.field(f, 'artist', 'artist'), nums);
      add(right, this.field(f, 'album', 'album'), this.field(f, 'album artist', 'albumArtist'),
        this.field(f, 'genre', 'genre'));
    }
    return add(el('div', 'cols'), this.cover(f), left, right);
  }

  shut() {
    if (!this.app.shell.overlay.classList.contains('wizard'))
      return false;
    this.form = null;
    return true;
  }

  draw(f) {
    if (this.shut())
      return;
    const tok = {};
    f.tok = tok;
    this.close = this.app.shell.dialog((box) => {
      f.box = box;
      if (f.step === 'look') {
        this.drawLook(f, box);
        return;
      }
      const save = el('button', 'btn big f-b8 press dflt', 'save');
      const no = el('button', 'btn big f-b8 press', 'cancel');
      const btns = add(el('div', 'btns'), save, no);
      f.save = save;
      add(box, el('div', 'head f-uc21', 'edit tags'));
      if (f.step === 'form') {
        box.classList.add('zf');
        box.classList.toggle('all', f.album);
        if (!(this.app.hello && this.app.hello.noNet)) {
          const look = el('button', 'btn big f-b8 press lf', 'look up');
          look.onclick = () => this.look(f);
          btns.insertBefore(look, save);
        }
        if (f.left)
          box.appendChild(el('div', 'txt f-sb10', songs(f.left) + ' not supported'));
        f.err = el('div', 'err f-sb10', f.why || '');
        add(box, this.body(f), ...(f.album ? this.titles(f) : []), f.err, btns);
        save.onclick = () => this.save(f);
        no.onclick = () => this.leave(f);
        this.touch(f);
        (box.querySelector('.edit') || no).focus();
        return;
      }
      f.text = el('div', 'txt f-sb10', f.step === 'saving' ? saving(f.last) : 'loading');
      add(box, f.text, btns);
      save.disabled = true;
      no.disabled = f.step === 'saving';
      no.onclick = () => this.end();
    }, () => {
      if (f.tok === tok)
        this.gone(f);
    });
  }

  gone(f) {
    this.close = null;
    if (this.form !== f)
      return;
    if (f.step === 'look')
      this.back(f);
    else if (f.step === 'form' && this.dirty(f))
      this.ask(f);
    else
      this.form = null;
  }

  leave(f) {
    if (this.dirty(f))
      this.ask(f);
    else
      this.end();
  }

  ask(f) {
    if (this.shut())
      return;
    const tok = {};
    f.tok = tok;
    f.step = 'ask';
    this.close = this.app.shell.dialog((box) => {
      f.box = box;
      const yes = el('button', 'btn big f-b8 press', 'yes');
      const no = el('button', 'btn big f-b8 press', 'no');
      const stay = el('button', 'btn big f-b8 press', 'cancel');
      const back = () => {
        f.step = 'form';
        this.draw(f);
      };
      yes.disabled = !this.fine(f);
      yes.onclick = () => {
        back();
        this.save(f);
      };
      no.onclick = () => this.end();
      stay.onclick = back;
      box.classList.add('msg');
      add(box, el('div', 'head f-uc21', 'save changes'),
        el('div', 'txt f-sb10', 'You\'re about to close the tag editor. Do you want to save your changes?'),
        add(el('div', 'btns'), yes, no, stay));
      stay.focus();
    }, () => {
      if (this.form !== f || f.tok !== tok)
        return;
      f.step = 'form';
      this.draw(f);
    });
  }

  asks(f) {
    const out = [];
    for (const s of f.songs) {
      const b = {};
      for (const [n, v] of Object.entries(f.now))
        if (shown(s, n) !== v)
          b[n] = v;
      if (f.titles.has(s.id))
        b.title = f.titles.get(s.id);
      for (const [a, c] of PAIRS)
        if (b[a] !== undefined || b[c] !== undefined) {
          b[a] = b[a] !== undefined ? b[a] : s[a] || '';
          b[c] = b[c] !== undefined ? b[c] : s[c] || '';
        }
      if (Object.keys(b).length)
        out.push(Object.assign(b, { track: s.id, size: s.size, mtime: s.mtime }));
    }
    return out;
  }

  async save(f) {
    if (f.step !== 'form' || !this.dirty(f) || !this.fine(f))
      return;
    const list = this.asks(f);
    if (!list.length) {
      this.end();
      return;
    }
    if (this.busy) {
      f.why = this.app.why({ why: 'tags' });
      this.draw(f);
      return;
    }
    this.busy = f;
    f.step = 'saving';
    f.why = '';
    f.last = null;
    this.draw(f);
    try {
      for (let i = 0; i < list.length; i++) {
        const b = Object.assign(list[i], { snapRev: this.music.snap });
        if (!i)
          b.first = true;
        if (i + 1 === list.length)
          b.last = f.sent = true;
        await this.app.request('TAG_SET', b);
      }
    } catch (e) {
      if (this.busy !== f)
        return;
      this.busy = null;
      f.sent = false;
      if (this.form !== f) {
        this.app.fail('edit tags', e);
        return;
      }
      f.step = 'form';
      f.why = this.app.why(e);
      this.draw(f);
    }
  }

  state(b) {
    const f = this.busy && this.busy.sent ? this.busy : null;
    if (f && b.on && this.form === f) {
      f.last = b;
      f.text.textContent = saving(b);
      return;
    }
    this.app.shell.say('tags', b.on ? saving(b) : '');
    if (!f || b.on)
      return;
    this.busy = null;
    if (this.form === f)
      this.end();
    const why = (WHY.find(([k]) => b[k]) || [0, b.cut ? 'card busy' : ''])[1];
    const of = (b.of || 0) + f.left;
    if ((b.saved || 0) < of)
      this.app.fail('edit tags', { why: [b.saved ? b.saved + ' of ' + songs(of) + ' saved' : 'not saved',
        why || (b.saved === b.of ? 'not supported' : '')].filter(Boolean).join(', ') });
  }
}
