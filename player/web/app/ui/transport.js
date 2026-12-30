import { el, clear, icon, setIcon, noart } from './dom.js';
import { HEARTS } from '../music.js';
import { itemKey, artOf } from '../art.js';
import { SKIP_MS } from '../lib.js';
import * as L from '../link.js';

const HOLD_MS = 500;
const SEEK_STEP_MS = 250;
const SEEK_JUMP_MS = 5000;
const VOL_HIDE_MS = 1000;
const VOL_SEND_MS = 150;
const ROTATE_MS = 4000;
const ART = 42;

export function clock(ms) {
  const s = Math.max(0, Math.floor(ms / 1000));
  const ss = String(s % 60).padStart(2, '0');
  if (s < 3600)
    return Math.floor(s / 60) + ':' + ss;
  return Math.floor(s / 3600) + ':' + String(Math.floor(s / 60) % 60).padStart(2, '0') + ':' + ss;
}

export class Transport {
  constructor(app) {
    this.app = app;
    this.st = {};
    this.keyAt = 0;
    this.volTimer = 0;
    this.before = 0;
    this.beforeRev = undefined;
    this.muteSeen = false;
    this.b = {};
    for (const k of ['play', 'back', 'fwd', 'rep', 'shuf', 'list', 'np', 'full', 'exit'])
      this.b[k] = document.getElementById('tp-' + k);
    this.b.full.hidden = !document.fullscreenEnabled;
    this.frame = document.getElementById('frame');
    this.vol = document.getElementById('vol');
    this.volStatic = document.getElementById('vol-static');
    this.volVal = document.getElementById('vol-val');
    this.slider = document.getElementById('vol-slider');
    this.thumb = document.getElementById('vol-thumb');
    this.mute = document.getElementById('vol-mute');
    this.mini = document.getElementById('mini');
    this.artBox = noart(this.mini.querySelector('.art'));
    this.artTrack = undefined;
    this.title = this.mini.querySelector('.t');
    this.heart = this.mini.querySelector('.fav');
    this.heart.appendChild(icon('heart'));
    this.rot = 0;
    this.rotT = 0;
    this.rotTrack = undefined;
    this.sk = this.mini.querySelector('.sk');
    this.fill = this.sk.querySelector('i');
    this.p0 = this.mini.querySelector('.p0');
    this.p1 = this.mini.querySelector('.p1');
    app.shell.onLook((l) => this.draw(l));
    document.addEventListener('fullscreenchange', () => this.draw(this.look));
    this.bind();
    this.update({});
    setInterval(() => this.times(), 500);
  }

  draw(look) {
    this.look = look;
    setIcon(this.b.back, 'prev', look);
    setIcon(this.b.fwd, 'next', look);
    const book = !!this.st.book;
    for (const [b, name, text, say, turn] of [[this.b.rep, 'repeat', '-30', 'Back 30 seconds', 'Repeat'],
      [this.b.shuf, 'shuffle', '+30', 'Forward 30 seconds', 'Shuffle']]) {
      if (book)
        b.textContent = text;
      else
        setIcon(b, name, look);
      b.classList.toggle('f-caps8', book);
      b.setAttribute('aria-label', book ? say : turn);
    }
    setIcon(this.b.list, 'list', look);
    setIcon(this.b.np, 'nowplaying', look);
    const full = !!document.fullscreenElement;
    setIcon(this.b.full, full ? 'fullscreen-exit' : 'fullscreen', look);
    this.b.full.setAttribute('aria-label', full ? 'Exit full screen' : 'Full screen');
    setIcon(this.b.exit, 'np-close', look);
    setIcon(this.mute, this.muted() ? 'mute-on' : 'mute-off', look);
    setIcon(this.b.play, this.st.playing ? 'pause' : 'play', look);
  }

  send(cmd, extra = {}) {
    const p = this.app.player;
    if (this.app.flipping)
      return Promise.resolve();
    if (this.app.browser() && ['toggle', 'next', 'prev', 'seek', 'skip', 'shuffle', 'repeat'].includes(cmd)) {
      if (cmd === 'toggle' && !p.active())
        p.resume();
      else
        p.cmd(cmd, extra);
      this.times();
      return Promise.resolve();
    }
    const what = cmd === 'toggle' ? (this.st.playing ? 'pause' : 'play') : cmd === 'prev' ? 'previous' : cmd;
    return this.app.request('TRANSPORT', Object.assign({ cmd }, extra)).catch((e) => this.app.fail(what, e));
  }

  hold(btn, cmd, dir, win = globalThis) {
    let t = 0;
    let held = 0;
    let seeking = false;
    const stop = () => {
      win.clearTimeout(t);
      win.clearInterval(held);
    };
    btn.onpointerdown = (e) => {
      if (btn.disabled || e.button !== 0)
        return;
      seeking = false;
      t = win.setTimeout(() => {
        seeking = true;
        held = win.setInterval(() => {
          if (btn.disabled) {
            stop();
            return;
          }
          const pos = Math.round(this.position()) + dir * SEEK_JUMP_MS;
          this.send('seek', { seekMs: Math.max(0, Math.min(pos, this.st.durationMs || 0)) });
        }, SEEK_STEP_MS);
      }, HOLD_MS);
    };
    btn.onpointerup = stop;
    btn.onpointerleave = stop;
    btn.onpointercancel = stop;
    btn.onclick = () => {
      if (!seeking)
        this.send(cmd);
      seeking = false;
    };
    return stop;
  }

  bind() {
    this.b.play.onclick = () => this.send('toggle');
    this.hold(this.b.back, 'prev', -1);
    this.hold(this.b.fwd, 'next', 1);
    this.b.rep.onclick = () => (this.st.book ? this.send('skip', { skipMs: -SKIP_MS })
      : this.send('repeat', { repeat: this.st.repeat && this.st.repeat !== 'off' ? 'off' : 'all' }));
    this.b.shuf.onclick = () => (this.st.book ? this.send('skip', { skipMs: SKIP_MS })
      : this.send('shuffle', { on: !this.st.shuffle }));
    this.b.np.onclick = () => this.app.nowPlaying();
    this.b.full.onclick = () => {
      const p = document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen();
      p.catch((e) => this.app.fail('full screen', e));
    };
    this.b.exit.onclick = () => this.app.shell.back();
    this.mini.onclick = () => this.app.nowPlaying();
    this.heart.onclick = (e) => {
      e.stopPropagation();
      const m = this.app.music;
      if (m && this.st.track !== undefined)
        m.toggle(this.st.track, m.shownHeart(this.st));
    };
    this.sk.onclick = (e) => {
      e.stopPropagation();
      const r = e.currentTarget.getBoundingClientRect();
      const d = this.st.durationMs || 0;
      if (d)
        this.send('seek', { seekMs: Math.round(Math.max(0, Math.min(1, (e.clientX - r.left) / r.width)) * d) });
    };
    this.sk.onkeydown = (e) => this.seekKey(e);
    this.vol.onmouseenter = () => this.volOpen();
    this.vol.onmouseleave = () => {
      if (!this.vol.contains(document.activeElement))
        this.volClose();
    };
    this.vol.addEventListener('focusin', () => this.volOpen());
    this.vol.addEventListener('focusout', (e) => {
      if (!this.vol.contains(e.relatedTarget) && !this.vol.matches(':hover'))
        this.volClose();
    });
    this.slider.onpointerdown = (e) => {
      const r = this.slider.getBoundingClientRect();
      const rev = this.st.volRev;
      const move = (ev) => {
        if (this.st.volRev === rev)
          this.setVolume(((ev.clientX - r.left) / r.width) * this.maxPct());
      };
      move(e);
      const up = () => {
        removeEventListener('pointermove', move);
        removeEventListener('pointerup', up);
        removeEventListener('pointercancel', up);
      };
      addEventListener('pointermove', move);
      addEventListener('pointerup', up);
      addEventListener('pointercancel', up);
    };
    this.slider.onkeydown = (e) => {
      const v = this.st.volumePct || 0;
      const d = e.ctrlKey ? 10 : e.shiftKey ? 1 : 5;
      if (e.key === 'ArrowRight' || e.key === 'ArrowUp')
        this.setVolume(v + d);
      else if (e.key === 'ArrowLeft' || e.key === 'ArrowDown')
        this.setVolume(v - d);
      else if (e.key === 'PageUp')
        this.setVolume(v + 20);
      else if (e.key === 'PageDown')
        this.setVolume(v - 20);
      else
        return;
      e.preventDefault();
    };
    this.mute.onclick = () => this.flipMute();
  }

  seekKey(e) {
    const d = this.st.durationMs || 0;
    const k = e.key;
    const step = k === 'ArrowRight' || k === 'ArrowUp' ? 1 : k === 'ArrowLeft' || k === 'ArrowDown' ? -1 : 0;
    if (!step || !d)
      return;
    e.preventDefault();
    e.stopPropagation();
    const now = performance.now();
    if (e.repeat && now - this.keyAt < SEEK_STEP_MS)
      return;
    this.keyAt = now;
    this.send('seek', { seekMs: Math.max(0, Math.min(Math.round(this.position()) + step * SEEK_JUMP_MS, d)) });
  }

  volOpen() {
    clearTimeout(this.volTimer);
    this.vol.classList.add('open');
  }

  volClose() {
    this.volTimer = setTimeout(() => this.vol.classList.remove('open'), VOL_HIDE_MS);
  }

  maxPct() {
    return this.st.maxVolumePct || 100;
  }

  muted() {
    return this.st.volumePct === 0;
  }

  flipMute() {
    if (this.muted()) {
      this.setVolume((this.beforeRev === this.st.volRev && this.before) || 1);
      return;
    }
    this.before = this.st.volumePct || 0;
    this.beforeRev = this.st.volRev;
    this.muteSeen = false;
    this.setVolume(0);
  }

  setVolume(v) {
    const n = Math.max(0, Math.min(this.maxPct(), Math.round(v)));
    if (n === this.st.volumePct)
      return;
    this.st.volumePct = n;
    this.volumeView();
    if (this.st.browser) {
      this.app.player.volume(n);
      return;
    }
    this.volWant = { percent: n, volRev: this.st.volRev };
    if (this.volSendT)
      return;
    const send = () => {
      const v = this.volWant;
      this.volWant = undefined;
      this.app.request('VOLUME', v).catch((e) => {
        if (e.code !== L.E.expired)
          this.app.fail('volume', e);
      });
      this.volSendT = setTimeout(() => {
        this.volSendT = 0;
        if (this.volWant !== undefined)
          send();
      }, VOL_SEND_MS);
    };
    send();
  }

  position() {
    const s = this.st;
    if (s.browser)
      return this.app.player.position();
    let p = s.positionMs || 0;
    if (s.playing && !s.positionHeld) {
      const ran = performance.now() - this.app.stateAt + Number((s.sentMs || 0n) - (s.sampleMs || 0n));
      p += ran * (s.speedPct || 100) / 100;
    }
    return Math.min(p, s.durationMs || p);
  }

  update(st) {
    this.st = Object.assign({}, st);
    if (st.volRev === this.beforeRev) {
      if (st.volumePct === 0)
        this.muteSeen = true;
      else if (this.muteSeen)
        this.before = 0;
    }
    const has = !!st.title || st.track !== undefined;
    for (const k of ['play', 'back', 'fwd'])
      this.b[k].disabled = !has || !!this.app.flipping;
    for (const k of ['rep', 'shuf'])
      this.b[k].disabled = !!this.app.flipping;
    this.frame.classList.toggle('stopped', !has);
    this.frame.classList.toggle('playing', !!st.playing);
    this.ringView();
    this.b.rep.classList.toggle('on', !st.book && !!st.repeat && st.repeat !== 'off');
    this.b.shuf.classList.toggle('on', !st.book && !!st.shuffle);
    this.b.play.setAttribute('aria-label', st.playing ? 'Pause' : 'Play');
    if (this.look)
      this.draw(this.look);
    this.volumeView();
    this.rotate(itemKey(st));
    this.times();
    this.art(artOf(st));
    this.favView();
    if (this.app.mini)
      this.app.mini.update();
  }

  ringView() {
    const a = this.app;
    const alone = !!a.stations && a.stations.playing !== undefined && !a.browser() && this.st.source !== 'phone' && this.st.slots === 1;
    this.b.rep.hidden = this.b.shuf.hidden = alone;
  }

  rotate(track) {
    if (track === this.rotTrack)
      return;
    this.rotTrack = track;
    this.rot = 0;
    clearInterval(this.rotT);
    this.rotT = track === undefined ? 0 : setInterval(() => {
      this.rot++;
      this.times();
    }, ROTATE_MS);
  }

  favView() {
    const m = this.app.music;
    if (m && !this.favEar)
      this.favEar = m.on('favs', () => this.favView());
    const h = m ? m.shownHeart(this.st) : 'none';
    this.heart.hidden = !!this.st.book || this.st.track === undefined;
    const name = h === 'disliked' ? 'heart-broken' : 'heart';
    if (this.heart.dataset.icon !== name) {
      this.heart.dataset.icon = name;
      setIcon(this.heart, name);
    }
    this.heart.classList.toggle('on', h !== 'none');
    this.heart.setAttribute('aria-label', HEARTS[h].act);
  }

  reart() {
    const t = this.artTrack;
    this.artTrack = undefined;
    this.art(t);
  }

  art(track) {
    if (String(track) === String(this.artTrack))
      return;
    this.artTrack = track;
    noart(this.artBox);
    const m = this.app.music;
    if (track === undefined || !m)
      return;
    m.art.get(track, ART).then((url) => {
      if (!url || this.artTrack !== track)
        return;
      const img = el('img');
      img.alt = '';
      img.src = url;
      clear(this.artBox).appendChild(img);
    });
  }

  volumeView() {
    if (this.app.spectrum)
      this.app.spectrum.update();
    const has = this.st.volumePct !== undefined;
    const v = this.st.volumePct || 0;
    this.volStatic.textContent = !has ? '' : this.muted() ? 'MUTED' : 'VOLUME ' + v;
    this.volVal.textContent = has ? String(v).padStart(2, '0') : '';
    this.thumb.hidden = !has;
    this.thumb.style.left = (v / this.maxPct()) * 60 + 'px';
    this.mute.classList.toggle('on', this.muted());
    if (this.look)
      setIcon(this.mute, this.muted() ? 'mute-on' : 'mute-off', this.look);
  }

  times() {
    const s = this.st;
    const lines = [s.title, s.artist].filter(Boolean);
    this.title.textContent = lines.length ? lines[this.rot % lines.length] : '';
    const d = s.durationMs || 0;
    const p = this.position();
    this.p0.textContent = clock(p);
    this.p1.textContent = d ? '-' + clock(Math.max(0, d - p)) : '';
    this.fill.style.width = (d ? Math.min(1, p / d) * 100 : 0) + '%';
    this.sk.setAttribute('aria-valuemax', String(Math.round(d / 1000)));
    this.sk.setAttribute('aria-valuenow', String(Math.round(Math.min(p, d) / 1000)));
    this.sk.setAttribute('aria-valuetext', clock(p));
  }
}
