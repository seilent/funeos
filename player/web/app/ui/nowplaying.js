import * as L from '../link.js';
import { el, add, clear, place, icon, setIcon, noart, zoom } from './dom.js';
import { vlist, scrollbar, keyed } from './list.js';
import * as themes from './themes.js';
import { HEARTS } from '../music.js';
import { itemKey, artOf } from '../art.js';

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
const RISE_MS = [300, 600];
const RISE_LEAD_MS = 80;
const ROLES = ['translit', 'background', 'translation'];
const SHOW_MS = 400;
const GLIDE_MS = 800;
const GLIDE_W = 10;
const IN_MS = 500;
const SLIDE_MS = 2750;
const NEXT_IN_MS = 50;
const LEAST_MS = 300;
const BACK_MS = 250;
const INK_PX = 2;
const STILL = 0.85;
const UNISON = 'https://unison.betterlyrics.org/';
const LRC_RED = 'https://lrc.red/';

function way(ms) {
  return Math.abs(ms) + ' ms' + (ms > 0 ? ' ahead' : ms < 0 ? ' behind' : '');
}

function still() {
  return !!globalThis.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches;
}

function curve(name) {
  return getComputedStyle(document.documentElement).getPropertyValue(name).trim();
}

function timed(words) {
  return words ? new DataView(words.buffer, words.byteOffset, words.byteLength) : null;
}

function cuts(text, words) {
  const n = words ? Math.floor(words.length / SYL_BYTES) : 0;
  if (!n)
    return { lead: text, syl: [] };
  const raw = new TextEncoder().encode(text);
  const cut = new TextDecoder();
  const v = timed(words);
  const at = (i) => i < n ? v.getUint16(i * SYL_BYTES, true) & 0x7fff : raw.length;
  const syl = [];
  for (let i = 0; i < n; i++)
    syl.push(cut.decode(raw.subarray(at(i), at(i + 1))));
  return { lead: cut.decode(raw.subarray(0, at(0))), syl };
}

function fill(box, c) {
  if (c.lead)
    box.appendChild(document.createTextNode(c.lead));
  return c.syl.map((text) => {
    const node = el('span', 'syl', text);
    box.appendChild(node);
    return { node, from: 0, to: 0, on: false };
  });
}

function retime(syl, words, ms) {
  const v = timed(words);
  syl.forEach((s, i) => {
    s.from = ms + v.getInt32(i * SYL_BYTES + 2, true);
    s.to = ms + v.getInt32(i * SYL_BYTES + 6, true);
    s.node.style.transitionDuration = Math.min(RISE_MS[1], Math.max(RISE_MS[0], s.to - s.from)) + 'ms';
  });
}

function roles(ln) {
  const out = (ln.role || []).filter((r) => r.text && ROLES.includes(r.kind));
  return out.sort((a, b) => ROLES.indexOf(a.kind) - ROLES.indexOf(b.kind));
}

function wordsOf(r) {
  return r.kind === 'translation' ? null : r.words;
}

function shape(l) {
  return JSON.stringify([l.kind, l.lines.map((ln) =>
    [ln.text || '', cuts(ln.text || '', ln.words).syl, roles(ln).map((r) => [r.kind, r.text, cuts(r.text, wordsOf(r)).syl])])]);
}

function light(syl, pos) {
  for (const s of syl) {
    const on = s.from - RISE_LEAD_MS <= pos;
    if (on !== s.on) {
      s.on = on;
      s.node.classList.toggle('on', on);
    }
  }
}

function alpha(o) {
  return Number(getComputedStyle(o.box).opacity);
}

function fade(o, from, to, opts) {
  if (o.fade)
    o.fade.cancel();
  o.fade = o.box.animate({ opacity: [from, to] }, opts);
}

function shut(o) {
  for (const k of ['fade', 'slide', 'glide']) {
    if (o[k])
      o[k].cancel();
    o[k] = null;
  }
  o.open = false;
  o.gone = false;
  o.until = 0;
  o.box.classList.remove('open', 'out');
  o.box.style.top = '';
}

function clearIn(need, gap0, gap1) {
  if (gap0 >= need || gap1 <= need)
    return 0;
  return GLIDE_MS / GLIDE_W * ((GLIDE_W + 1) ** ((need - gap0) / (gap1 - gap0)) - 1);
}

function creditLink(text, url) {
  const a = el('a', 'link', text);
  a.dir = 'auto';
  a.href = url;
  a.target = '_blank';
  a.rel = 'noopener noreferrer';
  return a;
}

function creditRow(credit) {
  const [service, video, key, ...rest] = credit.split(';');
  const row = el('div', 'lycred f-sb10', 'lyrics from ');
  if (service === 'lrcred')
    return add(row, creditLink('lrc.red', LRC_RED));
  if (service !== 'unison')
    return null;
  row.appendChild(creditLink('unison', UNISON + (video ? 'song/' + encodeURIComponent(video) : '')));
  const name = rest.join(';');
  if (!name)
    return row;
  const who = key ? creditLink(name, UNISON + 'curator/' + encodeURIComponent(key)) : el('span', '', name);
  who.dir = 'auto';
  return add(row, document.createTextNode(', '), who);
}

export class NowPlaying {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.host = null;
    this.panel = 'list';
    this.queue = { rows: [], total: 0, asked: new Set(), rev: undefined };
    this.lyr = null;
    this.lyrAsk = null;
    this.shifts = 0;
    this.showEnds = 0;
    this.rows = null;
    this.lyrFrame = 0;
    this.lyrCredit = null;
    this.list = null;
    this.also = null;
    this.creditText = '';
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
      this.lyr = this.lyrAsk = null;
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
    document.addEventListener('visibilitychange', () => {
      if (document.hidden || !this.on() || this.panel !== 'lyrics')
        return;
      this.showEnds = performance.now() + 1;
      this.syncLyrics(true);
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
    if (this.on()) {
      this.drawPanel(true);
      this.app.backdrop.clips.look();
    }
  }

  paintToggle() {
    this.app.transport.b.list.classList.toggle('on', !!this.panel);
  }

  played() {
    if (!this.on())
      return;
    this.app.backdrop.clips.look();
    const v = this.app.view();
    const web = this.app.browser();
    if (itemKey(v) !== this.shown || web !== this.web) {
      this.lyr = this.lyrAsk = null;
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
      if (web && this.app.player.front !== this.front)
        this.list.scrollTop += (this.app.player.front - this.front) * ROW;
      this.front = this.app.player.front;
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
    this.creditLine = el('div', 'npcredit f-sb10', this.creditText);
    this.creditLine.dir = 'auto';
    add(info, this.artFrame, this.text, this.creditLine);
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
    this.shown = itemKey(s);
    clear(this.text);
    clear(this.artBox);
    this.artFrame.hidden = s.track === undefined && !s.title;
    if (this.artFrame.hidden)
      return;
    add(this.text, this.line('f-caps21 a', s.artist), this.line('f-uc18 b', s.album), this.line('f-sb18 c', s.title),
      s.track !== undefined && !s.book ? this.fav : null, this.sleepLine);
    this.paintFav();
    this.drawSleep();
    noart(this.artBox);
    this.music.art.get(artOf(s), ART).then((url) => {
      if (!url || !this.on() || this.shown !== itemKey(s))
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
    this.lyr = this.lyrAsk = null;
    if (!this.on())
      return;
    this.drawInfo(this.app.view());
    if (this.panel === 'lyrics')
      this.drawPanel(false);
    else if (this.list)
      this.list.repaint();
  }

  credit(s) {
    this.creditText = s;
    if (this.creditLine)
      this.creditLine.textContent = s;
  }

  tick() {
    if (!this.on())
      return;
    this.app.backdrop.clips.look();
    this.paintFav();
    this.drawSleep();
    const l = this.lyr;
    if (this.panel !== 'lyrics' || !l)
      return;
    if (this.lyrStale(l) && l.track === itemKey(this.app.view()))
      this.lyrics();
    this.syncLyrics();
  }

  lyrState() {
    const s = this.app.state || {};
    return [itemKey(s), s.lyrics, s.lyricsPlain, s.lyricsCrc, s.lyricsCrcFull, s.lyricsOffsetMs].join(',');
  }

  drawPanel(show, keep) {
    clear(this.paneBox);
    this.list = null;
    this.lyrSync = null;
    this.rows = null;
    clearInterval(this.syncT);
    this.showEnds = show ? performance.now() + SHOW_MS : 0;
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
      this.front = this.app.player.front;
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
    if (this.asks())
      this.also.queued();
  }

  asks() {
    return !!this.also && this.also.on();
  }

  need(i) {
    if (this.queue.rev === undefined)
      this.queue.rev = (this.app.state || {}).queueRev;
    const it = this.queue.rows[i];
    if (!it)
      this.want(Math.floor(i / PAGE) * PAGE);
    return it;
  }

  playAt(i) {
    if (this.app.browser()) {
      this.app.player.go(i);
      return;
    }
    if (!this.app.flipping)
      this.app.request('QUEUE_OP', { cmd: 'playAt', slot: i, rev: this.queue.rev }).catch((e) => this.app.fail('now playing', e));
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
          if (this.queue === q && (this.list || this.asks()))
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
    if (this.asks())
      this.also.queued();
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
    add(row, this.status(playing), song, add(el('div', 'rt'), r.book ? null : this.rate(r.first, playing)));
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
    add(row, this.status(playing), song, add(el('div', 'rt'), it.book ? null : this.rate(it.track, playing)));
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
      it.track !== undefined && !it.book ? ['Edit tags', () => this.music.tags.song(it.track, it.durationMs)] : null,
    ]);
    return this.keys(row);
  }

  async lyrics() {
    const s = this.app.view();
    const track = itemKey(s);
    if (track === undefined)
      return;
    const item = s.track !== undefined ? { track } : s.phoneFile !== undefined ? { phoneFile: s.phoneFile } :
      { service: s.service, serviceKey: s.serviceKey };
    const old = this.lyr && this.lyr.track === track ? this.lyr : null;
    this.lyr = old;
    if (old && this.lyrSync && !this.lyrBody.firstChild)
      this.drawLyrics(false);
    const sig = this.lyrState();
    if ((old && !this.lyrStale(old)) || (this.lyrAsk && this.lyrAsk.track === track && this.lyrAsk.sig === sig))
      return;
    const l = { track, sig, remote: s.track === undefined, lines: [], kind: null, credit: '', offsetMs: 0, want: 0,
      failed: false, asked: performance.now() };
    this.lyrAsk = l;
    let crc, full;
    let done = false;
    for (let restarts = 0; restarts < 3 && !done && this.lyrAsk === l;) {
      const body = Object.assign({ offset: l.lines.length }, item);
      if (crc !== undefined)
        body.have = crc;
      if (full !== undefined)
        body.haveFull = full;
      let r;
      try {
        r = await this.app.request('LYR_GET', body);
      } catch (e) {
        l.lines = [];
        l.failed = e.code !== L.E.notFound;
        done = true;
        break;
      }
      if ((r.offset || 0) === 0) {
        if (l.lines.length)
          restarts++;
        l.lines = [];
        l.offsetMs = r.offsetMs || 0;
        l.want = l.offsetMs;
        l.credit = r.credit || '';
      }
      if (r.crc !== undefined)
        crc = r.crc;
      if (r.crcFull !== undefined)
        full = r.crcFull;
      if (r.kind)
        l.kind = r.kind;
      l.lines.push(...(r.line || []));
      if (!r.more || !(r.line || []).length)
        done = true;
    }
    if (this.lyrAsk !== l)
      return;
    this.lyrAsk = null;
    if (!done)
      return;
    if (l.failed && old && this.lyr === old) {
      old.failed = true;
      old.asked = l.asked;
      old.sig = sig;
      return;
    }
    const shown = this.panel === 'lyrics' && this.on() && !!this.lyrSync;
    if (shown && old && this.lyr === old && old.lines.length && this.lyrBody.firstChild && shape(old) === shape(l)) {
      this.adopt(old, l);
      return;
    }
    this.lyr = l;
    if (shown)
      this.drawLyrics(!old || (!old.lines.length && l.lines.length > 0));
  }

  lyrStale(l) {
    return (this.lyrState() !== l.sig && !this.app.browser()) || (l.failed && performance.now() - l.asked >= RETRY_MS);
  }

  adopt(old, l) {
    l.at = old.at;
    l.carry = old.carry;
    l.pos = old.pos;
    if (this.shifts)
      l.want = old.want;
    this.lyr = l;
    if (l.kind === 'synced')
      this.rows.forEach((row, i) => this.setTimes(row, l.lines[i]));
    if (l.credit !== old.credit) {
      l.at = null;
      this.drawCredit();
      this.lyrSync();
    }
    this.drawOffset();
    this.syncLyrics(true);
  }

  drawCredit() {
    if (this.lyrCredit)
      this.lyrCredit.remove();
    this.lyrCredit = this.lyr.lines.length ? creditRow(this.lyr.credit) : null;
    add(this.lyrRows, this.lyrCredit);
  }

  drawLyrics(fresh) {
    const body = this.lyrBody;
    clear(body);
    const l = this.lyr;
    const rows = el('div', 'lyr');
    this.opened = new Set();
    this.glides = [];
    if (!l.lines.length)
      rows.appendChild(el('div', 'ly f-sb14 off', 'no lyrics'));
    this.rows = l.lines.map((ln) => {
      const row = this.lyrRow(ln, l.kind === 'synced');
      rows.appendChild(row.node);
      return row;
    });
    rows.classList.toggle('bysyl', this.rows.some((r) => r.syl.length));
    body.appendChild(rows);
    this.lyrRows = rows;
    this.drawCredit();
    this.drawOffset();
    l.at = null;
    l.carry = null;
    this.syncLyrics();
    if (this.lyrSync)
      this.lyrSync();
    clearInterval(this.syncT);
    if (l.kind === 'synced')
      this.syncT = setInterval(() => this.syncLyrics(), SYNC_MS);
    if (fresh && performance.now() >= this.showEnds && !still())
      this.comeIn();
  }

  comeIn() {
    this.lyrRows.animate({ opacity: [0, 1] }, { duration: IN_MS, easing: curve('--pop') });
    this.lyrRows.animate({ translate: ['-20px 0', '0 0'] }, { duration: SLIDE_MS, easing: curve('--slide') });
  }

  lyrRow(ln, synced) {
    const node = el('div', 'ly f-sb14');
    const line = el('div', 'line');
    line.dir = 'auto';
    node.appendChild(line);
    const row = { node, syl: [], roles: [], back: null };
    if (!synced) {
      line.textContent = ln.text || '';
      return row;
    }
    const c = cuts(ln.text || '', ln.words);
    const rest = el('div', 'rest');
    const sung = el('div', 'sung');
    sung.setAttribute('aria-hidden', 'true');
    add(line, rest, sung);
    fill(rest, c);
    row.main = fill(sung, c);
    row.syl.push(...row.main);
    for (const r of roles(ln)) {
      const box = el('div', 'role f-sb10');
      box.dir = 'auto';
      const syl = fill(box, cuts(r.text, wordsOf(r)));
      const o = { box, syl, rest: syl.length ? 1 : STILL, open: false, gone: false, until: 0, fade: null, slide: null, glide: null };
      if (!syl.length)
        box.classList.add('still');
      node.appendChild(box);
      row.roles.push(o);
      if (r.kind === 'background' && syl.length)
        row.back = { o, syl, to: 0 };
      else
        row.syl.push(...syl);
    }
    this.setTimes(row, ln);
    return row;
  }

  setTimes(row, ln) {
    const ms = ln.ms || 0;
    retime(row.main, ln.words, ms);
    roles(ln).forEach((r, i) => retime(row.roles[i].syl, wordsOf(r), ms));
    if (row.back)
      row.back.to = row.back.syl[row.back.syl.length - 1].to;
  }

  drawOffset() {
    const box = this.offBox;
    const l = this.lyr;
    if (!box)
      return;
    const on = !!l && l.kind === 'synced' && !l.remote;
    if (this.lyrH !== undefined)
      place(this.lyrBody, 4, on ? 20 + ROW : 20, this.rowsW, on ? this.lyrH - ROW : this.lyrH);
    if (on && box.contains(this.offValue)) {
      this.offValue.textContent = way(l.want);
      return;
    }
    clear(box);
    if (!on)
      return;
    this.offValue = el('div', 'ta f-caps8', way(l.want));
    const val = add(el('div', 'v'), el('div', 'tt f-sb14', 'offset'), this.offValue);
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
    this.syncLyrics(true);
    let got = ms;
    this.shifts++;
    try {
      const r = await this.app.request('LYR_OFFSET', { track: l.track, ms });
      if (r.ms !== undefined)
        got = r.ms;
    } catch (e) {
      this.app.fail('lyrics offset', e);
      got = was;
    }
    this.shifts--;
    const cur = this.lyr;
    if (cur && cur.track === l.track && cur.want === ms && got !== ms) {
      cur.want = got;
      this.drawOffset();
      this.syncLyrics(true);
    }
  }

  syncLyrics(force) {
    const l = this.lyr;
    if (!l || l.kind !== 'synced' || !this.lyrBody || !this.rows)
      return;
    const pos = this.app.transport.position() + l.want - l.offsetMs;
    let at = -1;
    for (let i = 0; i < l.lines.length; i++)
      if ((l.lines[i].ms || 0) <= pos)
        at = i;
    if (!force && l.at !== null && at < l.at && (l.lines[l.at].ms || 0) - pos < BACK_MS)
      at = l.at;
    const row = this.rows[at];
    if (at !== l.at)
      this.turn(l, at, pos, l.at === null || still() || document.hidden || performance.now() < this.showEnds);
    if (row) {
      light(row.syl, pos);
      if (row.back)
        light(row.back.syl, pos);
    }
    const c = l.carry && l.carry.back;
    if (c) {
      light(c.syl, pos);
      const gone = c.to <= pos;
      if (gone !== c.o.gone) {
        c.o.gone = gone;
        fade(c.o, alpha(c.o), gone ? 0 : c.o.rest, { duration: still() ? 0 : FADE_MS, fill: 'forwards' });
      }
    }
    const next = this.rows[at + 1];
    const lit = c || (row && (row.syl.length || row.back)) ||
      (next && (next.syl.length || (l.lines[at + 1].ms || 0) - pos < 2 * SYNC_MS));
    if (lit && pos !== l.pos && !this.lyrFrame)
      this.lyrFrame = requestAnimationFrame(() => {
        this.lyrFrame = 0;
        if (this.lyrBody.isConnected)
          this.syncLyrics();
      });
    l.pos = pos;
  }

  turn(l, at, pos, quiet) {
    const row = this.rows[at];
    const prev = this.rows[at - 1];
    const left = this.rows[l.at];
    const carry = prev && prev.back && prev.back.to > pos ? prev : null;
    const want = new Set(row ? row.roles : []);
    if (carry)
      want.add(carry.back.o);
    if (row) {
      light(row.syl, pos);
      if (row.back)
        light(row.back.syl, pos);
    }
    if (carry)
      light(carry.back.syl, pos);
    const z = zoom();
    const now = performance.now();
    const spot = (n) => n.getBoundingClientRect();
    const nodes = this.rows.map((r) => r.node);
    if (this.lyrCredit)
      nodes.push(this.lyrCredit);
    const was = nodes.map(spot);
    const kept = carry && carry.back.o.open && !carry.back.o.until && !carry.back.o.gone ? carry.back.o : null;
    const keptWas = kept ? spot(kept.box) : null;
    const out = [];
    for (const o of this.opened)
      if (!want.has(o) && !o.until)
        out.push({ o, a: alpha(o), top: (spot(o.box).top - spot(o.box.parentNode).top) / z });
    for (const g of this.glides)
      g.cancel();
    this.glides = [];
    for (const { o, a, top } of out) {
      if (quiet || a <= 0.05) {
        this.close(o);
        continue;
      }
      if (o.glide)
        o.glide.cancel();
      o.box.classList.add('out');
      o.box.style.top = top + 'px';
      o.until = now + FADE_MS;
      fade(o, a, 0, { duration: FADE_MS, fill: 'forwards' });
      const f = o.fade;
      f.onfinish = () => {
        if (o.fade === f)
          this.close(o);
      };
    }
    const fresh = new Map();
    for (const o of want) {
      if (o.open && !o.until && !o.gone)
        continue;
      fresh.set(o, o.open ? alpha(o) : null);
      if (o.fade)
        o.fade.cancel();
      o.fade = null;
      o.gone = false;
      o.open = true;
      o.until = 0;
      o.box.classList.remove('out');
      o.box.classList.add('open');
      o.box.style.top = '';
      this.opened.add(o);
    }
    this.rows.forEach((r) => {
      r.node.classList.toggle('past', r === left);
      r.node.classList.toggle('now', r === row);
      r.node.classList.toggle('carry', r === carry);
    });
    if (quiet)
      this.lyrRows.classList.add('snap');
    const body = this.lyrBody;
    body.scrollTop = row ? Math.max(0, row.node.offsetTop + row.node.offsetHeight / 2 - body.clientHeight / 2) : 0;
    const is = nodes.map(spot);
    const dist = (i) => (was[i].top - is[i].top) / z;
    const jump = !quiet && Math.abs(dist(Math.max(at, 0))) > body.clientHeight;
    l.at = at;
    l.carry = carry;
    if (quiet || jump) {
      for (const o of [...this.opened])
        if (!want.has(o))
          this.close(o);
      this.lyrRows.classList.add('snap');
      void this.lyrRows.offsetWidth;
      this.lyrRows.classList.remove('snap');
      if (jump)
        this.comeIn();
      if (this.lyrSync)
        this.lyrSync();
      return;
    }
    let hold = 0;
    for (const o of this.opened)
      hold = Math.max(hold, o.until - now);
    const view = spot(body);
    const near = (r) => r.bottom > view.top - view.height && r.top < view.bottom + view.height;
    const glide = { duration: GLIDE_MS, delay: hold, fill: 'backwards', easing: curve('--glide') };
    const go = (node, d) => {
      const g = node.animate({ translate: ['0 ' + d + 'px', '0 0'] }, glide);
      this.glides.push(g);
      return g;
    };
    nodes.forEach((n, i) => {
      if (Math.abs(dist(i)) >= 0.5 && (near(was[i]) || near(is[i])))
        go(n, dist(i));
    });
    if (kept) {
      const d = (keptWas.top - was[at - 1].top - spot(kept.box).top + spot(carry.node).top) / z;
      if (Math.abs(d) >= 0.5)
        kept.glide = go(kept.box, d);
    }
    if (this.glides.length)
      this.glides[this.glides.length - 1].onfinish = () => {
        if (this.lyrSync && body.isConnected)
          this.lyrSync();
      };
    const pop = curve('--pop');
    const slide = curve('--slide');
    for (const i of [at - 1, at]) {
      let last = -NEXT_IN_MS;
      for (const o of this.rows[i] ? this.rows[i].roles : []) {
        if (!fresh.has(o))
          continue;
        const need = o.box.offsetTop + o.box.offsetHeight - INK_PX;
        const below = this.rows[i + 1];
        const room = (tops) => ((nodes[i + 1] ? tops[i + 1].top : view.bottom) - tops[i].top) / z;
        last = Math.max(last + NEXT_IN_MS, clearIn(need, room(was), room(is)));
        const from = fresh.get(o);
        const delay = hold + last;
        if (from === null && i === at && below && (l.lines[at + 1].ms || 0) - pos - delay < LEAST_MS) {
          fade(o, 0, 0, { duration: 0, fill: 'forwards' });
          o.gone = true;
          continue;
        }
        fade(o, from || 0, o.rest, { duration: IN_MS, delay, fill: 'backwards', easing: pop });
        if (from === null)
          o.slide = o.box.animate({ transform: ['translateX(-20px)', 'none'] },
            { duration: SLIDE_MS, delay, fill: 'backwards', easing: slide });
      }
    }
  }

  close(o) {
    shut(o);
    this.opened.delete(o);
  }
}
