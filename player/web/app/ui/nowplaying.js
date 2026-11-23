import * as L from '../link.js';
import { el, add, clear, place, icon, setIcon, noart } from './dom.js';
import { vlist, scrollbar, keyed } from './list.js';

const ART = 144;
const ROW = 55;
const PAGE = 100;
const ROWS_W = 289;
const BAR_X = 297;
const BACKOFF = String(L.C.backoffMs).split(',').map(Number);
const SYNC_MS = 250;

export class NowPlaying {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.host = null;
    this.panel = 'list';
    this.queue = { rows: [], total: 0, asked: new Set(), rev: undefined };
    this.lyr = null;
    this.list = null;
    this.tries = 0;
    this.music.on('track', () => this.track());
    this.music.on('queue', () => this.requeue());
    this.music.on('lib', () => {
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
    });
    const btn = app.transport.b.list;
    btn.onclick = () => this.toggle();
    app.shell.onLook((l) => {
      this.look = l;
      if (this.fav)
        setIcon(this.fav, 'npmix', l);
      this.paintToggle();
    });
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'nowplaying';
  }

  resized() {
    if (this.on())
      this.drawPanel(false, this.list ? this.list.scrollTop : undefined);
  }

  leave() {
    this.host = null;
    this.list = null;
    clearInterval(this.syncT);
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
    const web = this.app.player.active();
    if (v.track !== this.shown || web !== this.web) {
      this.lyr = null;
      this.drawInfo(v);
      if (this.panel === 'lyrics' || web !== this.web)
        this.drawPanel(false);
    }
    if (this.panel && this.heading() !== this.head)
      this.drawPanel(false);
    this.paintFav();
    if (this.list) {
      this.list.resize(this.size());
      this.list.repaint();
    }
  }

  size() {
    const p = this.app.player;
    if (p.active())
      return p.queue.length;
    return this.queue.total + (p.queue.length ? 1 + p.queue.length : 0);
  }

  render(host, args, entering) {
    this.host = host;
    this.web = this.app.player.active();
    this.app.backdrop.show(true);
    const s = this.app.view();
    const info = el('div', 'npinfo');
    this.artFrame = el('div', 'npart' + (entering ? ' show' : ''));
    this.artBox = el('div', 'art');
    this.artFrame.appendChild(this.artBox);
    this.text = el('div', 'nptext' + (entering ? ' show' : ''));
    this.fav = el('button', 'npfav');
    this.fav.onclick = () => {
      const t = this.app.view().track;
      if (t !== undefined)
        this.music.toggle(t);
    };
    setIcon(this.fav, 'npmix', this.look || 'dark');
    add(info, this.artFrame, this.text);
    host.appendChild(info);
    host.appendChild(el('div', 'npfade'));
    this.paneBox = el('div', 'nppanel');
    host.appendChild(this.paneBox);
    this.drawInfo(s);
    this.drawPanel(entering);
  }

  line(cls, text) {
    const l = el('div', 'l ' + cls);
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
      this.fav);
    this.paintFav();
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

  paintFav() {
    if (!this.fav)
      return;
    const v = this.app.view();
    const on = v.browser ? v.track !== undefined && this.music.fav(v.track) : !!v.favorite;
    this.fav.classList.toggle('on', on);
    this.fav.setAttribute('aria-label', on ? 'Remove from favorites' : 'Favorite');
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
    if (this.panel === 'lyrics')
      this.syncLyrics();
  }

  drawPanel(show, keep) {
    clear(this.paneBox);
    this.list = null;
    this.lyrSync = null;
    clearInterval(this.syncT);
    this.web = this.app.player.active();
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
      body.appendChild(this.lyrBody);
    }
    requestAnimationFrame(() => {
      if (!body.isConnected)
        return;
      const h = body.clientHeight - 40;
      if (this.panel === 'lyrics') {
        place(this.lyrBody, 4, 20, ROWS_W, h);
        this.lyrSync = scrollbar(body, this.lyrBody, { at: BAR_X, from: 20, to: 20 + h, step: ROW, line: true });
        return;
      }
      this.list = vlist(body, {
        x: 4, y: 20, w: ROWS_W, h, pitch: ROW, cls: 'qlist', bar: BAR_X, line: true,
        row: (i) => this.qrow(i),
      });
      this.list.resize(this.size());
      const p = this.app.player;
      const at = p.active() ? p.at : (this.app.state || {}).slot;
      if (keep !== undefined)
        this.list.scrollTop = keep;
      else if (at !== undefined && at >= 0)
        this.list.scrollTop = Math.max(0, at * ROW - h / 2);
      if (p.active())
        return;
      if (this.queue.rev === undefined)
        this.requeue();
      else
        this.want(0);
    });
    if (this.panel === 'lyrics')
      this.lyrics();
  }

  heading() {
    if (this.panel === 'lyrics')
      return 'lyrics';
    if (this.web)
      return 'in this browser';
    return this.queue.total || !this.app.player.queue.length ? 'now playing' : '';
  }

  requeue() {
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
        setTimeout(() => this.want(at), BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)]);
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
      this.list.repaint();
    }
  }

  brow(i) {
    const p = this.app.player;
    const r = p.queue[i];
    const row = el('div', 'tlrow');
    if (!r)
      return row;
    const off = p.blocked(r);
    if (off)
      row.classList.add('off');
    const playing = p.active() && i === p.at;
    if (playing)
      row.classList.add('playing');
    const song = el('div', 'song');
    add(song, el('div', 'tt f-sb14', r.name || ''), el('div', 'ta f-caps8', off ? r.why || 'not playable here' : r.artist || ''));
    add(row, this.status(playing), song, add(el('div', 'rt'), this.rate(r.first, playing)));
    if (!off)
      row.onclick = () => p.go(i);
    return this.keys(row);
  }

  rate(track, playing) {
    if (track === undefined)
      return null;
    const on = this.music.fav(track);
    const b = el('button', 'nprate' + (playing ? ' now' : '') + (on ? ' on' : ''));
    b.tabIndex = -1;
    b.setAttribute('aria-label', on ? 'Remove from favorites' : 'Favorite');
    setIcon(b, 'npfav', this.look || 'dark');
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
    if (this.app.player.active())
      return this.brow(i);
    const q = this.queue;
    if (i === q.total)
      return el('div', 'tlsec f-zlc23', 'in this browser');
    if (i > q.total)
      return this.brow(i - q.total - 1);
    const it = q.rows[i];
    const row = el('div', 'tlrow');
    if (!it) {
      this.want(Math.floor(i / PAGE) * PAGE);
      return row;
    }
    const s = this.app.state || {};
    const playing = s.slot === i;
    if (playing)
      row.classList.add('playing');
    const song = el('div', 'song');
    add(song, el('div', 'tt f-sb14', it.title || ''), el('div', 'ta f-caps8', (it.artists || []).join(', ')));
    add(row, this.status(playing), song, add(el('div', 'rt'), this.rate(it.track, playing)));
    const op = (cmd) => () => this.app.request('QUEUE_OP', { cmd, slot: i, rev: q.rev })
      .catch((e) => this.app.fail('queue', e));
    row.onclick = op('playAt');
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', op('playAt')],
      ['Play next', op('playNext')],
      ['Remove from Now Playing', op('remove')],
      it.track !== undefined ? ['Properties', () => this.music.props(it.track)] : null,
    ]);
    return this.keys(row);
  }

  async lyrics() {
    const s = this.app.view();
    const track = s.track;
    if (track === undefined)
      return;
    if (!this.lyr || this.lyr.track !== track) {
      this.lyr = { track, lines: [], kind: null, offsetMs: 0, done: false };
      const l = this.lyr;
      let crc;
      for (let restarts = 0; restarts < 3 && !l.done;) {
        const body = { track, offset: l.lines.length };
        if (crc !== undefined)
          body.have = crc;
        let r;
        try {
          r = await this.app.request('LYR_GET', body);
        } catch (e) {
          l.done = true;
          l.none = true;
          break;
        }
        if ((r.offset || 0) === 0 && l.lines.length) {
          restarts++;
          l.lines = [];
        }
        if (r.crc !== undefined)
          crc = r.crc;
        if (r.kind)
          l.kind = r.kind;
        if (r.offsetMs !== undefined)
          l.offsetMs = r.offsetMs;
        l.lines.push(...(r.line || []));
        if (!r.more || !(r.line || []).length)
          l.done = true;
      }
    }
    const l = this.lyr;
    if (l && l.track === track && this.panel === 'lyrics' && this.on())
      this.drawLyrics();
  }

  drawLyrics() {
    const body = this.lyrBody;
    clear(body);
    const l = this.lyr;
    const rows = el('div', 'lyr');
    if (!l.lines.length)
      rows.appendChild(el('div', 'ly f-sb14 off', 'no lyrics'));
    for (const ln of l.lines)
      rows.appendChild(el('div', 'ly f-sb14', ln.text || ''));
    body.appendChild(rows);
    l.at = -1;
    this.syncLyrics();
    if (this.lyrSync)
      this.lyrSync();
    clearInterval(this.syncT);
    if (l.kind === 'synced')
      this.syncT = setInterval(() => this.syncLyrics(), SYNC_MS);
  }

  syncLyrics() {
    const l = this.lyr;
    if (!l || l.kind !== 'synced' || !this.lyrBody)
      return;
    const pos = this.app.transport.position() + (l.offsetMs || 0);
    let at = -1;
    for (let i = 0; i < l.lines.length; i++)
      if ((l.lines[i].ms || 0) <= pos)
        at = i;
    const rows = this.lyrBody.querySelectorAll('.ly');
    rows.forEach((r, i) => r.classList.toggle('now', i === at));
    if (at >= 0 && rows[at] && at !== l.at) {
      l.at = at;
      this.lyrBody.scrollTop = Math.max(0, rows[at].offsetTop - this.lyrBody.clientHeight / 2);
    }
  }
}

