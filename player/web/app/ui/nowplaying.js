import * as L from '../link.js';
import { el, add, clear, place, icon, setIcon, noart } from './dom.js';
import { vlist, scrollbar, keyed } from './list.js';
import * as themes from './themes.js';
import { HEARTS } from '../music.js';

const ART = 144;
const FRAME = 154;
const FRAME_TOP = 67;
const FRAME_BOTTOM = 394;
const ROW = 55;
const ROW_H = 50;
const PAGE = 100;
const LIST_W = 310;
const ROWS_W = 289;
const BAR_X = 297;
const BACKOFF = String(L.C.backoffMs).split(',').map(Number);
const SYNC_MS = 250;
const RETRY_MS = L.C.stateIntervalMs;
const STEP_MS = 100;
const COARSE_MS = 1000;
const OFFSET_MAX = L.C.lyrOffsetMaxMs;
const SYL_BYTES = 10;
const FADE_MS = 100;
const ROLES = ['translit', 'background', 'translation'];

function way(ms) {
  return Math.abs(ms) + ' ms' + (ms > 0 ? ' ahead' : ms < 0 ? ' behind' : '');
}

function lyrKey(s) {
  return s.track !== undefined ? s.track : s.phoneFile !== undefined ? 'p' + s.phoneFile : undefined;
}

function sylRow(box, text, words, ms) {
  const n = words ? Math.floor(words.length / SYL_BYTES) : 0;
  if (!n) {
    box.textContent = text;
    return [];
  }
  const raw = new TextEncoder().encode(text);
  const cut = new TextDecoder();
  const v = new DataView(words.buffer, words.byteOffset, words.byteLength);
  const at = (i) => i < n ? v.getUint16(i * SYL_BYTES, true) & 0x7fff : raw.length;
  if (at(0) > 0)
    box.appendChild(document.createTextNode(cut.decode(raw.subarray(0, at(0)))));
  const out = [];
  for (let i = 0; i < n; i++) {
    const from = ms + v.getInt32(i * SYL_BYTES + 2, true);
    const to = ms + v.getInt32(i * SYL_BYTES + 6, true);
    const node = el('span', 'syl', cut.decode(raw.subarray(at(i), at(i + 1))));
    if (to > from && to - from < FADE_MS)
      node.style.transitionDuration = to - from + 'ms';
    box.appendChild(node);
    out.push({ node, from, to, on: false });
  }
  return out;
}

function light(syl, pos) {
  for (const s of syl) {
    const on = s.from <= pos;
    if (on !== s.on) {
      s.on = on;
      s.node.classList.toggle('on', on);
    }
  }
}

export class NowPlaying {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.host = null;
    this.panel = 'list';
    this.queue = { rows: [], total: 0, asked: new Set(), rev: undefined };
    this.lyr = null;
    this.rows = null;
    this.lyrFrame = 0;
    this.list = null;
    this.tries = 0;
    this.music.on('track', () => this.track());
    this.music.on('queue', () => this.requeue());
    for (const name of ['lib', 'favs'])
      this.music.on(name, () => {
        this.paintFav();
        if (this.list)
          this.list.repaint();
      });
    app.on('STATE', () => this.tick());
    app.player.on(() => this.played());
    app.on('QUEUE', (b) => this.take(b));
    app.on('lost', () => {
      this.queue = { rows: [], total: 0, asked: new Set(), rev: undefined };
      this.lyr = null;
      if (this.on()) {
        this.drawInfo({});
        this.drawPanel(false);
      }
    });
    const btn = app.transport.b.list;
    btn.onclick = () => this.toggle();
    app.shell.onLook((l) => {
      this.look = l;
      this.paintFav();
      this.paintToggle();
    });
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'nowplaying';
  }

  resized() {
    if (!this.on())
      return;
    this.fitArt();
    this.drawPanel(false, this.list ? this.list.scrollTop : undefined);
  }

  fitArt() {
    const w = themes.form() === 'phone' ? Math.min(FRAME, this.host.clientHeight - FRAME_BOTTOM - FRAME_TOP) : FRAME;
    this.artFrame.style.width = this.artFrame.style.height = w < FRAME ? w + 'px' : '';
  }

  leave() {
    this.host = null;
    this.list = null;
    clearInterval(this.syncT);
    clearInterval(this.sleepT);
    this.app.backdrop.show(false);
  }

  toggle() {
    const s = this.app.view();
    const order = s.browser || s.lyrics || s.lyricsPlain ? ['list', 'lyrics', ''] : ['list', ''];
    this.panel = order[(order.indexOf(this.panel) + 1) % order.length];
    this.paintToggle();
    if (this.on())
      this.drawPanel(true);
  }

  paintToggle() {
    this.app.transport.b.list.classList.toggle('on', !!this.panel);
  }

  played() {
    if (!this.on())
      return;
    const v = this.app.view();
    const web = this.app.browser();
    if (v.track !== this.shown || web !== this.web) {
      this.lyr = null;
      this.drawInfo(v);
      if (this.panel === 'lyrics' || web !== this.web)
        this.drawPanel(false);
    }
    if (this.panel && this.heading() !== this.head)
      this.drawPanel(false);
    this.paintFav();
    this.drawSleep();
    if (this.list) {
      this.list.resize(this.size());
      this.refocus();
    }
  }

  size() {
    return this.app.browser() ? this.app.player.queue.length : this.queue.total;
  }

  render(host, args, entering) {
    this.host = host;
    this.web = this.app.browser();
    this.app.backdrop.show(true);
    const s = this.app.view();
    const info = el('div', 'npinfo');
    this.artFrame = el('div', 'npart' + (entering ? ' show' : ''));
    this.artBox = el('div', 'art');
    this.artFrame.appendChild(this.artBox);
    this.text = el('div', 'nptext' + (entering ? ' show' : ''));
    this.fav = el('button', 'npfav');
    this.fav.onclick = () => {
      const v = this.app.view();
      if (v.track !== undefined)
        this.music.toggle(v.track, this.music.shownHeart(v));
    };
    this.sleepLine = this.line('f-caps8 sl', '');
    add(info, this.artFrame, this.text);
    host.appendChild(info);
    host.appendChild(el('div', 'npfade'));
    this.paneBox = el('div', 'nppanel');
    host.appendChild(this.paneBox);
    this.fitArt();
    this.drawInfo(s);
    this.drawPanel(entering);
    clearInterval(this.sleepT);
    this.sleepT = setInterval(() => this.drawSleep(), 1000);
  }

  line(cls, text) {
    const l = el('div', 'l ' + cls);
    l.dir = 'auto';
    l.appendChild(add(el('span'), el('span', 'glow'), document.createTextNode(text || '')));
    return l;
  }

  drawInfo(s) {
    this.shown = s.track;
    clear(this.text);
    clear(this.artBox);
    this.artFrame.hidden = s.track === undefined && !s.title;
    if (this.artFrame.hidden)
      return;
    add(this.text, this.line('f-caps21 a', s.artist), this.line('f-uc18 b', s.album), this.line('f-sb18 c', s.title),
      s.track !== undefined ? this.fav : null, this.sleepLine);
    this.paintFav();
    this.drawSleep();
    noart(this.artBox);
    if (s.track !== undefined)
      this.music.art.get(s.track, ART).then((url) => {
        if (!url || !this.on() || this.app.view().track !== s.track)
          return;
        const img = el('img');
        img.alt = '';
        img.src = url;
        clear(this.artBox).appendChild(img);
      });
  }

  drawSleep() {
    const n = this.sleepLine;
    if (!n)
      return;
    const s = this.app.state || {};
    let text = '';
    if (!this.app.browser() && s.sleepEnd)
      text = 'bedtime timer end of track';
    else if (!this.app.browser() && s.sleepLeftS) {
      const left = s.sleepLeftS - (performance.now() - this.app.stateAt) / 1000;
      text = 'bedtime timer ' + Math.max(1, Math.ceil(left / 60)) + ' min left';
    }
    const t = n.firstChild.lastChild;
    if (t.data !== text)
      t.data = text;
    n.hidden = !text;
  }

  paintFav() {
    if (!this.fav)
      return;
    const h = this.music.shownHeart(this.app.view());
    const name = h === 'disliked' ? 'npmix-broken' : 'npmix';
    const look = this.look || 'dark';
    if (this.fav.dataset.icon !== name + look) {
      this.fav.dataset.icon = name + look;
      setIcon(this.fav, name, look);
    }
    this.fav.classList.toggle('on', h !== 'none');
    this.fav.setAttribute('aria-label', HEARTS[h].act);
  }

  track() {
    this.lyr = null;
    if (!this.on())
      return;
    this.drawInfo(this.app.view());
    if (this.panel === 'lyrics')
      this.drawPanel(false);
    else if (this.list)
      this.list.repaint();
  }

  tick() {
    if (!this.on())
      return;
    this.paintFav();
    this.drawSleep();
    const s = this.app.state || {};
    const l = this.lyr;
    if (this.panel !== 'lyrics' || !l || !l.done)
      return;
    const pushed = this.lyrState() !== this.lyrSig && !this.app.browser() && l.track === lyrKey(s);
    if (pushed || (l.failed && performance.now() - l.asked >= RETRY_MS)) {
      this.lyr = null;
      this.lyrics();
      return;
    }
    this.syncLyrics();
  }

  lyrState() {
    const s = this.app.state || {};
    return [s.track, s.phoneFile, s.lyrics, s.lyricsPlain, s.lyricsCrc, s.lyricsCrcFull, s.lyricsOffsetMs].join(',');
  }

  drawPanel(show, keep) {
    clear(this.paneBox);
    this.list = null;
    this.lyrSync = null;
    clearInterval(this.syncT);
    this.web = this.app.browser();
    this.text.classList.toggle('cut', !!this.panel);
    if (!this.panel)
      return;
    const tl = el('div', 'tracklist' + (show ? ' show' : ''));
    this.head = this.heading();
    add(tl, el('div', 'tri'), this.head ? el('div', 'head f-zlc23', this.head) : null);
    const body = el('div', 'body');
    tl.appendChild(body);
    this.paneBox.appendChild(tl);
    if (this.panel === 'lyrics') {
      this.lyrBody = el('div', 'lyrsc');
      this.offBox = el('div', 'lyoff');
      add(body, this.offBox, this.lyrBody);
    }
    requestAnimationFrame(() => {
      if (!body.isConnected)
        return;
      const h = body.clientHeight - 40;
      const cut = LIST_W - body.clientWidth;
      this.rowsW = ROWS_W - cut;
      if (this.panel === 'lyrics') {
        this.lyrH = h;
        place(this.offBox, 4, 20, this.rowsW, ROW_H);
        place(this.lyrBody, 4, 20, this.rowsW, h);
        this.lyrSync = scrollbar(body, this.lyrBody, { beside: BAR_X - 4 - ROWS_W, step: ROW, line: true });
        this.lyrics();
        return;
      }
      this.list = vlist(body, {
        x: 4, y: 20, w: this.rowsW, h, pitch: ROW, cls: 'qlist', bar: BAR_X - cut, line: true,
        row: (i) => this.qrow(i),
      });
      this.list.resize(this.size());
      const web = this.app.browser();
      const at = web ? this.app.player.at : (this.app.state || {}).slot;
      if (keep !== undefined)
        this.list.scrollTop = keep;
      else if (at !== undefined && at >= 0)
        this.list.scrollTop = Math.max(0, at * ROW + ROW_H / 2 - h / 2);
      if (web)
        return;
      if (this.queue.rev === undefined)
        this.requeue();
      else
        this.want(0);
    });
  }

  heading() {
    if (this.panel === 'lyrics')
      return 'lyrics';
    return this.web ? 'in this browser' : 'now playing';
  }

  requeue() {
    this.moving = false;
    this.queue = { rows: [], total: this.queue.total, asked: new Set(), rev: (this.app.state || {}).queueRev };
    if (this.list) {
      this.want(0);
      this.list.repaint();
    }
  }

  want(at) {
    const q = this.queue;
    if (q.asked.has(at))
      return;
    q.asked.add(at);
    const body = { cmd: 'page', offset: at, count: PAGE };
    if (q.rev !== undefined)
      body.rev = q.rev;
    this.app.request('QUEUE_OP', body).then(() => {
      this.tries = 0;
    }, (e) => {
      q.asked.delete(at);
      if (e.code === L.E.busy)
        setTimeout(() => {
          if (this.queue === q && this.list)
            this.want(at);
        }, BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)]);
    });
  }

  take(b) {
    const q = this.queue;
    if (q.rev !== undefined && b.rev !== q.rev)
      return;
    q.rev = b.rev;
    if (b.total !== undefined)
      q.total = b.total;
    const items = b.item || [];
    for (let i = 0; i < items.length; i++)
      q.rows[(b.offset || 0) + i] = items[i];
    if (this.list && this.heading() !== this.head)
      this.drawPanel(false);
    else if (this.list) {
      this.list.resize(this.size());
      this.refocus();
    }
  }

  refocus() {
    const at = this.focusAt;
    if (at === undefined || !this.list)
      return;
    const row = [...this.list.querySelectorAll('.tlrow')].find((x) => x.dataset.i === String(at));
    if (row) {
      this.focusAt = undefined;
      row.focus();
    }
  }

  nudge(d) {
    const a = document.activeElement;
    if (!this.on() || !this.list || !a || !this.list.contains(a) || a.dataset.i === undefined)
      return;
    const i = Number(a.dataset.i);
    const p = this.app.player;
    if (this.app.browser()) {
      if (i + d >= 0 && i + d < p.queue.length) {
        this.focusAt = i + d;
        p.move(i, i + d);
      }
      return;
    }
    this.move(i, i + d);
  }

  move(i, j) {
    const q = this.queue;
    if (j < 0 || j >= q.total || this.moving || this.app.flipping)
      return;
    this.focusAt = j;
    this.moving = true;
    this.app.request('QUEUE_OP', { cmd: 'move', slot: i, to: j, rev: q.rev }).catch((e) => {
      if (this.queue === q) {
        this.moving = false;
        this.focusAt = undefined;
      }
      this.app.fail('now playing', e);
    });
  }

  brow(i, at) {
    const p = this.app.player;
    const r = p.queue[i];
    const row = el('div', 'tlrow');
    if (!r)
      return row;
    row.dataset.i = String(at);
    const off = p.blocked(r);
    if (off)
      row.classList.add('off');
    const playing = p.active() && i === p.at;
    if (playing)
      row.classList.add('playing');
    const song = el('div', 'song');
    song.dir = 'auto';
    add(song, el('div', 'tt f-sb14', r.name || ''), el('div', 'ta f-caps8', off ? r.why || 'not playable here' : r.artist || ''));
    add(row, this.status(playing), song, add(el('div', 'rt'), this.rate(r.first, playing)));
    if (!off)
      row.onclick = () => p.go(i);
    return this.keys(row);
  }

  rate(track, playing) {
    if (track === undefined)
      return null;
    const h = this.music.heart(track);
    const b = el('button', 'nprate' + (playing ? ' now' : '') + (h !== 'none' ? ' on' : ''));
    b.tabIndex = -1;
    b.setAttribute('aria-label', HEARTS[h].act);
    setIcon(b, h === 'disliked' ? 'npfav-broken' : 'npfav', this.look || 'dark');
    b.onclick = (e) => {
      e.stopPropagation();
      this.music.toggle(track);
    };
    return b;
  }

  status(on) {
    const st = el('div', 'st');
    if (on)
      st.appendChild(icon('nowplaying'));
    return st;
  }

  keys(row) {
    keyed(row);
    row.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' && !e.altKey && row.onclick) {
        e.preventDefault();
        row.onclick(e);
      }
    });
    return row;
  }

  qrow(i) {
    if (this.app.browser())
      return this.brow(i, i);
    const q = this.queue;
    const it = q.rows[i];
    const row = el('div', 'tlrow');
    if (!it) {
      this.want(Math.floor(i / PAGE) * PAGE);
      return row;
    }
    row.dataset.i = String(i);
    const s = this.app.state || {};
    const playing = s.slot === i;
    if (playing)
      row.classList.add('playing');
    const song = el('div', 'song');
    song.dir = 'auto';
    add(song, el('div', 'tt f-sb14', it.title || ''), el('div', 'ta f-caps8', (it.artists || []).join(', ')));
    add(row, this.status(playing), song, add(el('div', 'rt'), this.rate(it.track, playing)));
    const op = (cmd) => () => {
      if (!this.app.flipping)
        this.app.request('QUEUE_OP', { cmd, slot: i, rev: q.rev }).catch((e) => this.app.fail('now playing', e));
    };
    row.onclick = op('playAt');
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', op('playAt')],
      ['Play next', op('playNext')],
      '-',
      ['Move up', i > 0 ? () => this.move(i, i - 1) : null],
      ['Move down', i + 1 < q.total ? () => this.move(i, i + 1) : null],
      ['Remove from Now Playing', op('remove')],
      it.track !== undefined ? ['Properties', () => this.music.props(it.track)] : null,
    ]);
    return this.keys(row);
  }

  async lyrics() {
    const s = this.app.view();
    const track = lyrKey(s);
    if (track === undefined)
      return;
    const phoneFile = s.track === undefined ? s.phoneFile : undefined;
    const old = this.lyr;
    if (old && old.done && old.track === track && !this.app.browser() && this.lyrState() !== this.lyrSig)
      this.lyr = null;
    if (!this.lyr || this.lyr.track !== track) {
      const l = { track, phone: phoneFile !== undefined, lines: [], kind: null, offsetMs: 0, want: 0, done: false,
        failed: false, asked: performance.now() };
      this.lyr = l;
      this.lyrSig = this.lyrState();
      let crc, full;
      for (let restarts = 0; restarts < 3 && !l.done && this.lyr === l;) {
        const body = l.phone ? { phoneFile, offset: l.lines.length } : { track, offset: l.lines.length };
        if (crc !== undefined)
          body.have = crc;
        if (full !== undefined)
          body.haveFull = full;
        let r;
        try {
          r = await this.app.request('LYR_GET', body);
        } catch (e) {
          l.lines = [];
          l.done = true;
          l.failed = e.code !== L.E.notFound;
          break;
        }
        if ((r.offset || 0) === 0) {
          if (l.lines.length)
            restarts++;
          l.lines = [];
          l.offsetMs = r.offsetMs || 0;
          l.want = l.offsetMs;
        }
        if (r.crc !== undefined)
          crc = r.crc;
        if (r.crcFull !== undefined)
          full = r.crcFull;
        if (r.kind)
          l.kind = r.kind;
        l.lines.push(...(r.line || []));
        if (!r.more || !(r.line || []).length)
          l.done = true;
      }
    }
    const l = this.lyr;
    if (l && l.track === track && l.done && this.panel === 'lyrics' && this.on())
      this.drawLyrics();
  }

  drawLyrics() {
    const body = this.lyrBody;
    clear(body);
    const l = this.lyr;
    const rows = el('div', 'lyr');
    if (!l.lines.length)
      rows.appendChild(el('div', 'ly f-sb14 off', 'no lyrics'));
    this.rows = l.lines.map((ln) => {
      const row = this.lyrRow(ln);
      rows.appendChild(row.node);
      return row;
    });
    rows.classList.toggle('bysyl', this.rows.some((r) => r.syl.length));
    body.appendChild(rows);
    this.drawOffset();
    l.at = -1;
    this.syncLyrics();
    if (this.lyrSync)
      this.lyrSync();
    clearInterval(this.syncT);
    if (l.kind === 'synced')
      this.syncT = setInterval(() => this.syncLyrics(), SYNC_MS);
  }

  lyrRow(ln) {
    const node = el('div', 'ly f-sb14');
    const ms = ln.ms || 0;
    const main = el('div', 'line');
    main.dir = 'auto';
    const row = { node, syl: sylRow(main, ln.text || '', ln.words, ms), back: null };
    node.appendChild(main);
    const roles = (ln.role || []).filter((r) => r.text && ROLES.includes(r.kind));
    roles.sort((a, b) => ROLES.indexOf(a.kind) - ROLES.indexOf(b.kind));
    for (const r of roles) {
      const box = el('div', 'role f-sb10');
      box.dir = 'auto';
      const syl = sylRow(box, r.text, r.kind === 'translation' ? null : r.words, ms);
      if (!syl.length)
        box.classList.add('still');
      node.appendChild(box);
      if (r.kind === 'background' && syl.length) {
        box.classList.add('back');
        row.back = { box, syl, to: syl[syl.length - 1].to };
      } else {
        row.syl.push(...syl);
      }
    }
    return row;
  }

  drawOffset() {
    const box = this.offBox;
    const l = this.lyr;
    if (!box)
      return;
    clear(box);
    const on = !!l && l.kind === 'synced' && !l.phone;
    if (this.lyrH !== undefined)
      place(this.lyrBody, 4, on ? 20 + ROW : 20, this.rowsW, on ? this.lyrH - ROW : this.lyrH);
    if (!on)
      return;
    const val = add(el('div', 'v'), el('div', 'tt f-sb14', 'offset'), el('div', 'ta f-caps8', way(l.want)));
    const step = (d) => (e) => this.shift(d * (e.shiftKey ? COARSE_MS : STEP_MS));
    const less = el('button', 'btn f-b7 press', '-');
    less.setAttribute('aria-label', 'Lyrics ' + STEP_MS + ' ms behind');
    less.onclick = step(-1);
    const more = el('button', 'btn f-b7 press', '+');
    more.setAttribute('aria-label', 'Lyrics ' + STEP_MS + ' ms ahead');
    more.onclick = step(1);
    add(box, val, el('span', 'sp'), less, more);
  }

  async shift(d) {
    const l = this.lyr;
    if (!l || l.kind !== 'synced')
      return;
    const ms = Math.max(-OFFSET_MAX, Math.min(OFFSET_MAX, l.want + d));
    if (ms === l.want)
      return;
    const was = l.want;
    l.want = ms;
    this.drawOffset();
    this.syncLyrics();
    try {
      const r = await this.app.request('LYR_OFFSET', { track: l.track, ms });
      if (this.lyr === l && l.want === ms && r.ms !== undefined && r.ms !== ms)
        l.want = r.ms;
    } catch (e) {
      this.app.fail('lyrics offset', e);
      if (this.lyr === l && l.want === ms)
        l.want = was;
    }
    if (this.lyr === l) {
      this.drawOffset();
      this.syncLyrics();
    }
  }

  syncLyrics() {
    const l = this.lyr;
    if (!l || l.kind !== 'synced' || !this.lyrBody || !this.rows)
      return;
    const pos = this.app.transport.position() + l.want - l.offsetMs;
    let at = -1;
    for (let i = 0; i < l.lines.length; i++)
      if ((l.lines[i].ms || 0) <= pos)
        at = i;
    const row = this.rows[at];
    if (at !== l.at) {
      const old = l.at < at && l.carry && l.carry.back.to > pos ? l.carry : null;
      const prev = this.rows[at - 1];
      l.at = at;
      l.carry = prev && prev.back && prev.back.to > pos ? prev : null;
      if (old)
        old.back.box.classList.add('gone');
      for (const r of this.rows) {
        r.node.classList.toggle('now', r === row);
        r.node.classList.toggle('carry', r === l.carry || r === old);
      }
      if (row)
        this.lyrBody.scrollTop =
          Math.max(0, row.node.offsetTop + row.node.offsetHeight / 2 - this.lyrBody.clientHeight / 2);
    }
    const c = l.carry && l.carry.back;
    if (row) {
      light(row.syl, pos);
      if (row.back)
        light(row.back.syl, pos);
    }
    if (c) {
      light(c.syl, pos);
      c.box.classList.toggle('gone', c.to <= pos);
    }
    const next = this.rows[at + 1];
    const lit = c || (row && (row.syl.length || row.back)) || (next && next.syl.length);
    if (lit && pos !== l.pos && !this.lyrFrame)
      this.lyrFrame = requestAnimationFrame(() => {
        this.lyrFrame = 0;
        if (this.lyr === l && this.lyrBody.isConnected)
          this.syncLyrics();
      });
    l.pos = pos;
  }
}
