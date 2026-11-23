import { el, clear, setIcon, noart } from './dom.js';

const HOLD_MS = 500;
const SEEK_STEP_MS = 250;
const SEEK_JUMP_MS = 5000;
const VOL_HIDE_MS = 1000;
const VOL_SEND_MS = 150;
const ART = 48;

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
    this.at = 0;
    this.held = 0;
    this.volTimer = 0;
    this.before = 0;
    this.b = {};
    for (const k of ['play', 'back', 'fwd', 'rep', 'shuf', 'list', 'np'])
      this.b[k] = document.getElementById('tp-' + k);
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
    this.fill = this.mini.querySelector('.sk i');
    this.p0 = this.mini.querySelector('.p0');
    this.p1 = this.mini.querySelector('.p1');
    app.shell.onLook((l) => this.draw(l));
    this.bind();
    this.update({});
    setInterval(() => this.times(), 500);
  }

  draw(look) {
    this.look = look;
    setIcon(this.b.back, 'prev', look);
    setIcon(this.b.fwd, 'next', look);
    setIcon(this.b.rep, 'repeat', look);
    setIcon(this.b.shuf, 'shuffle', look);
    setIcon(this.b.list, 'list', look);
    setIcon(this.b.np, 'nowplaying', look);
    setIcon(this.mute, this.muted() ? 'mute-on' : 'mute-off', look);
    setIcon(this.b.play, this.st.playing ? 'pause' : 'play', look);
  }

  send(cmd, extra = {}) {
    return this.app.request('TRANSPORT', Object.assign({ cmd }, extra)).catch((e) => this.app.fail('transport', e));
  }

  hold(btn, cmd, dir) {
    let t = 0;
    let seeking = false;
    const stop = () => {
      clearTimeout(t);
      clearInterval(this.held);
      this.held = 0;
    };
    btn.onpointerdown = (e) => {
      if (btn.disabled || e.button !== 0)
        return;
      seeking = false;
      t = setTimeout(() => {
        seeking = true;
        this.held = setInterval(() => {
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
  }

  bind() {
    this.b.play.onclick = () => this.send('toggle');
    this.hold(this.b.back, 'prev', -1);
    this.hold(this.b.fwd, 'next', 1);
    this.b.rep.onclick = () => this.send('repeat', { repeat: this.st.repeat && this.st.repeat !== 'off' ? 'off' : 'all' });
    this.b.shuf.onclick = () => this.send('shuffle', { on: !this.st.shuffle });
    this.b.np.onclick = () => this.app.nowPlaying();
    this.mini.onclick = () => this.app.nowPlaying();
    this.mini.querySelector('.sk').onclick = (e) => {
      e.stopPropagation();
      const r = e.currentTarget.getBoundingClientRect();
      const d = this.st.durationMs || 0;
      if (d)
        this.send('seek', { seekMs: Math.round(Math.max(0, Math.min(1, (e.clientX - r.left) / r.width)) * d) });
    };
    this.vol.onmouseenter = () => {
      clearTimeout(this.volTimer);
      this.vol.classList.add('open');
    };
    this.vol.onmouseleave = () => {
      this.volTimer = setTimeout(() => this.vol.classList.remove('open'), VOL_HIDE_MS);
    };
    this.slider.onpointerdown = (e) => {
      const r = this.slider.getBoundingClientRect();
      const move = (ev) => this.setVolume(((ev.clientX - r.left) / r.width) * this.maxPct());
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
    this.mute.onclick = () => {
      if (this.muted())
        this.setVolume(this.before || 1);
      else {
        this.before = this.st.volumePct || 0;
        this.setVolume(0);
      }
    };
  }

  maxPct() {
    return this.st.maxVolumePct || 100;
  }

  muted() {
    return this.st.volumePct === 0;
  }

  setVolume(v) {
    const n = Math.max(0, Math.min(this.maxPct(), Math.round(v)));
    if (n === this.st.volumePct)
      return;
    this.st.volumePct = n;
    this.volumeView();
    this.volWant = n;
    if (this.volSendT)
      return;
    const send = () => {
      const v = this.volWant;
      this.volWant = undefined;
      this.app.request('VOLUME', { percent: v }).catch((e) => this.app.fail('volume', e));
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
    let p = s.positionMs || 0;
    if (s.playing && !s.positionHeld)
      p += performance.now() - this.at + Number((s.sentMs || 0n) - (s.sampleMs || 0n));
    return Math.min(p, s.durationMs || p);
  }

  update(st) {
    this.st = Object.assign({}, st);
    this.at = performance.now();
    const has = !!st.title || st.track !== undefined;
    for (const k of ['play', 'back', 'fwd'])
      this.b[k].disabled = !has;
    this.frame.classList.toggle('stopped', !has);
    this.frame.classList.toggle('playing', !!st.playing);
    this.b.rep.classList.toggle('on', !!st.repeat && st.repeat !== 'off');
    this.b.shuf.classList.toggle('on', !!st.shuffle);
    this.b.play.setAttribute('aria-label', st.playing ? 'Pause' : 'Play');
    if (this.look)
      this.draw(this.look);
    this.volumeView();
    this.times();
    this.art(st.track);
  }

  reart() {
    const t = this.artTrack;
    this.artTrack = undefined;
    this.art(t);
  }

  art(track) {
    if (track === this.artTrack)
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
    const np = this.frame.dataset.page === 'nowplaying';
    this.title.textContent = np ? s.album || '' : s.title || '';
    const d = s.durationMs || 0;
    const p = this.position();
    this.p0.textContent = clock(p);
    this.p1.textContent = '-' + clock(Math.max(0, d - p));
    this.fill.style.width = (d ? Math.min(1, p / d) * 100 : 0) + '%';
  }
}
