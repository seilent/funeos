import * as L from '../link.js';
import { el, add, clear, icon, setIcon, noart } from './dom.js';
import { vlist } from './list.js';

const ART = 144;
const ROW = 55;
const PAGE = 100;
const LIST_W = 310;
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
    this.music.on('lib', () => this.paintFav());
    app.on('STATE', () => this.tick());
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
        setIcon(this.fav, 'npfav', l);
      this.paintToggle();
    });
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'nowplaying';
  }

  resized() {
    if (this.on())
      this.drawPanel(false);
  }

  leave() {
    this.host = null;
    this.list = null;
    clearInterval(this.syncT);
    this.app.backdrop.show(false);
  }

  toggle() {
    const s = this.app.state || {};
    const order = s.lyrics || s.lyricsPlain ? ['list', 'lyrics', ''] : ['list', ''];
    this.panel = order[(order.indexOf(this.panel) + 1) % order.length];
    this.paintToggle();
    if (this.on())
      this.drawPanel(true);
  }

  paintToggle() {
    this.app.transport.b.list.classList.toggle('on', !!this.panel);
  }

  render(host, args, entering) {
    this.host = host;
    this.app.backdrop.show(true);
    const s = this.app.state || {};
    const info = el('div', 'npinfo');
    const art = el('div', 'npart' + (entering ? ' show' : ''));
    this.artBox = el('div', 'art');
    art.appendChild(this.artBox);
    this.text = el('div', 'nptext' + (entering ? ' show' : ''));
    this.fav = el('button', 'npfav press');
    this.fav.onclick = () => {
      const t = (this.app.state || {}).track;
      if (t !== undefined)
        this.music.toggle(t);
    };
    setIcon(this.fav, 'npfav', this.look || 'dark');
    add(info, art, this.text);
    host.appendChild(info);
    this.paneBox = el('div', 'nppanel');
    host.appendChild(this.paneBox);
    this.drawInfo(s);
    this.drawPanel(entering);
  }

  line(cls, text) {
    const l = el('div', 'l ' + cls);
    add(l, el('span', 'glow'), document.createTextNode(text || ''));
    return l;
  }

  drawInfo(s) {
    clear(this.text);
    clear(this.artBox);
    if (s.track === undefined && !s.title)
      return;
    add(this.text, this.line('f-caps21 a', s.artist), this.line('f-uc18 b', s.album), this.line('f-sb18 c', s.title),
      this.fav);
    this.paintFav();
    noart(this.artBox);
    if (s.track !== undefined)
      this.music.art.get(s.track, ART).then((url) => {
        if (!url || !this.on() || (this.app.state || {}).track !== s.track)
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
    const on = !!(this.app.state || {}).favorite;
    this.fav.classList.toggle('on', on);
    this.fav.setAttribute('aria-label', on ? 'Remove from favorites' : 'Favorite');
  }

  track() {
    this.lyr = null;
    if (!this.on())
      return;
    this.drawInfo(this.app.state || {});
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

  drawPanel(show) {
    clear(this.paneBox);
    this.list = null;
    clearInterval(this.syncT);
    if (!this.panel)
      return;
    const tl = el('div', 'tracklist' + (show ? ' show' : ''));
    add(tl, el('div', 'tri'), el('div', 'head f-zlc23', this.panel === 'lyrics' ? 'lyrics' : 'now playing'));
    const body = el('div', 'body');
    tl.appendChild(body);
    this.paneBox.appendChild(tl);
    if (this.panel === 'lyrics') {
      body.classList.add('text');
      this.lyrBody = body;
      this.lyrics();
      return;
    }
    requestAnimationFrame(() => {
      if (!body.isConnected)
        return;
      const h = body.clientHeight - 40;
      this.list = vlist(body, {
        x: 4, y: 20, w: LIST_W - 8, h, pitch: ROW, cls: 'qlist',
        row: (i) => this.qrow(i),
      });
      this.list.resize(this.queue.total);
      if (this.queue.rev === undefined)
        this.requeue();
      else
        this.want(0);
      const slot = (this.app.state || {}).slot;
      if (slot !== undefined)
        this.list.scrollTop = Math.max(0, slot * ROW - h / 2);
    });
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
    if (this.list) {
      this.list.resize(q.total);
      this.list.repaint();
    }
  }

  qrow(i) {
    const q = this.queue;
    const it = q.rows[i];
    const row = el('div', 'tlrow');
    if (!it) {
      this.want(Math.floor(i / PAGE) * PAGE);
      return row;
    }
    const s = this.app.state || {};
    if (s.slot === i)
      row.classList.add('playing');
    const song = el('div', 'song');
    add(song, el('div', 'tt f-sb14', it.title || ''), el('div', 'ta f-caps8', (it.artists || []).join(', ')));
    const fav = el('div', 'rt');
    if (it.track !== undefined && this.music.fav(it.track)) {
      const h = el('i', 'fav on');
      h.appendChild(icon('heart'));
      fav.appendChild(h);
    }
    add(row, el('div', 'st'), song, fav);
    const op = (cmd) => () => this.app.request('QUEUE_OP', { cmd, slot: i, rev: q.rev })
      .catch((e) => this.app.fail('queue', e));
    row.onclick = op('playAt');
    row.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', op('playAt')],
      ['Play next', op('playNext')],
      ['Remove from Now Playing', op('remove')],
      it.track !== undefined ? ['Properties', () => this.music.props(it.track)] : null,
    ]);
    return row;
  }

  async lyrics() {
    const s = this.app.state || {};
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
    if (l.none || !l.lines.length)
      rows.appendChild(el('div', 'ly f-sb14 off', 'no lyrics'));
    for (const ln of l.lines)
      rows.appendChild(el('div', 'ly f-sb14', ln.text || ''));
    body.appendChild(rows);
    l.at = -1;
    this.syncLyrics();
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

