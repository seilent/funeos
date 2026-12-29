import { el, add, clear, icon } from './dom.js';
import * as themes from './themes.js';
import { ROW, scrollbar } from './list.js';
import { gridMilliHz } from '../eq.js';
import * as L from '../link.js';
import { utf8, text } from '../bytes.js';

const LFM_AUTH = 'https://www.last.fm/api/auth/';
const LFM_KEY = 32;
const SCROB_ROWS = new Map([['signedOut', 'Signed out'], ['again', 'Refused'], ['signingIn', 'Signing in'],
  ['paused', 'Paused'], ['phoneInUse', 'On phone'], ['waiting', 'Waiting'], ['phoneUser', 'From the phone app']]);
const NO_WIFI = 'The device needs Wi-Fi for this.';
const LOGS_IN = 'Song names and file paths are in the logs. Pairings, logins and Wi-Fi passwords are left out.';
const LOGS_OPEN = 'On a Wi-Fi you share with others, someone could read them during the download.';
const LOGS_FAILED = 'The logs were not downloaded. You can try again in a minute.';
const LOGS_BUSY = 'The logs are being copied already. You can try again in a minute.';
const LOGS_KEEP_MS = 60000;
const SYNC_PAIR = 'Open Device sync on each player to pair.';
const SYNC_HELD = 'Some changes are made when Device sync is open on the player.';
const SYNC_SAME = 'Removed on one, removed on all';
const SYNC_AGAIN_MS = 5000;
const SYNC_MODES = [['fill', 'Add only'], ['same', 'Same on all']];

const THEMES = [['system', 'follow system'], ['dark', 'dark'], ['light', 'light']];
const GROUPS = [['software', 'software'], ['device', 'device']];
const WORDS = new Map([['eq', 'EQ'], ['usb', 'USB'], ['dsd', 'DSD'], ['dop', 'DoP'], ['pcm', 'PCM'], ['mtp', 'MTP'],
  ['led', 'LED'], ['dac', 'DAC'], ['wi-fi', 'Wi-Fi'], ['ui', 'UI'], ['adb', 'ADB'], ['gpu', 'GPU'], ['hz', 'Hz'],
  ['khz', 'kHz'], ['db', 'dB'], ['pin', 'PIN'], ['tidal', 'TIDAL'], ['sd', 'SD'], ['replaygain', 'ReplayGain'],
  ['chu', 'Chu'], ['moy', 'Moy'], ['jan', 'Jan'], ['meier', 'Meier']]);

export function sentence(text) {
  let first = true;
  return String(text || '').toLowerCase().replace(/[a-z0-9]+(?:-[a-z0-9]+)*/g, (w) => {
    const kept = WORDS.get(w);
    const out = kept || (first ? w.charAt(0).toUpperCase() + w.slice(1) : w);
    first = false;
    return out;
  });
}

function help(r) {
  let text = r.sub || '';
  for (const w of r.word || [])
    text = text.replace(w, sentence(w));
  return text && el('div', 'note f-sb10', text.charAt(0).toUpperCase() + text.slice(1));
}

function lines(text) {
  const out = new Map();
  for (const ln of (text || '').split('\n')) {
    const at = ln.indexOf('=');
    if (at > 0)
      out.set(ln.slice(0, at), ln.slice(at + 1));
  }
  return out;
}

function nameParts(cls, s) {
  const d = el('div', cls);
  let at = 0;
  for (let i = 0; i < s.length; i++) {
    if (s[i] === '.' || s[i] === '_' || s[i] === '-') {
      d.appendChild(document.createTextNode(s.slice(at, i + 1)));
      d.appendChild(document.createElement('wbr'));
      at = i + 1;
    }
  }
  d.appendChild(document.createTextNode(s.slice(at)));
  return d;
}

function choice(cls, label, on, pick, disabled, key) {
  const c = el('span', cls + ' f-sb10' + (on ? ' on' : '') + (disabled ? ' off' : ''));
  c.tabIndex = disabled ? -1 : 0;
  c.dataset.key = key;
  c.setAttribute('role', cls === 'radio' ? 'radio' : 'checkbox');
  c.setAttribute('aria-checked', String(on));
  const box = el('span', 'box');
  if (cls === 'check')
    box.appendChild(icon('check'));
  add(c, box, document.createTextNode(label));
  if (!disabled) {
    c.onclick = pick;
    c.onkeydown = (e) => {
      if (e.key === ' ' || e.key === 'Enter') {
        e.preventDefault();
        pick();
      }
    };
  }
  return c;
}

export function bandHz(grid) {
  const mhz = gridMilliHz(grid);
  const hz = Math.floor((mhz + 500) / 1000);
  if (hz < 1000)
    return hz + ' Hz';
  const d = Math.floor((mhz + 50000) / 100000);
  return Math.floor(d / 10) + (d % 10 ? '.' + (d % 10) : '') + ' kHz';
}

export function gainText(g10) {
  return (g10 > 0 ? '+' : '') + (g10 / 10).toFixed(1) + ' dB';
}

function slider(n, at, word, set, key, raw, ends, shown) {
  const wrap = el('div', ends ? 'srow ends' : 'srow');
  const s = el('span', ends ? 'slider short' : 'slider');
  s.tabIndex = 0;
  s.dataset.key = key;
  s.setAttribute('role', 'slider');
  const fill = el('i', 'fill');
  const thumb = el('b', 'thumb');
  add(s, fill, thumb);
  const out = el(ends ? 'div' : 'span', ends ? 'sval f-sb10' : 'val f-sb10');
  const clamp = (k) => Math.max(0, Math.min(n - 1, k));
  const known = Number.isFinite(at) && at >= 0;
  let cur = known ? clamp(at) : -1;
  const draw = (k) => {
    const x = 'calc((100% - 1px) * ' + (n > 1 ? k / (n - 1) : 0) + ')';
    s.classList.remove('unset');
    fill.style.width = x;
    thumb.style.left = x;
    out.textContent = word(k);
    s.setAttribute('aria-valuenow', String(k));
    s.setAttribute('aria-valuetext', word(k));
    if (shown)
      shown(k);
  };
  const rest = () => {
    if (known) {
      draw(cur);
      if (raw !== undefined)
        out.textContent = raw;
    } else {
      s.classList.add('unset');
      out.textContent = raw || '';
    }
  };
  rest();
  const go = (k) => {
    k = clamp(k);
    draw(k);
    if (k !== cur) {
      cur = k;
      set(k);
    }
  };
  s.onpointerdown = (e) => {
    if (e.button !== 0)
      return;
    const r = s.getBoundingClientRect();
    const pos = (ev) => Math.round(((ev.clientX - r.left) / r.width) * (n - 1));
    let k = pos(e);
    s.classList.add('drag');
    draw(Math.max(0, Math.min(n - 1, k)));
    const move = (ev) => {
      k = Math.max(0, Math.min(n - 1, pos(ev)));
      draw(k);
    };
    const up = (ev) => {
      removeEventListener('pointermove', move);
      removeEventListener('pointerup', up);
      removeEventListener('pointercancel', up);
      s.classList.remove('drag');
      if (ev.type === 'pointercancel')
        rest();
      else
        go(k);
    };
    addEventListener('pointermove', move);
    addEventListener('pointerup', up);
    addEventListener('pointercancel', up);
  };
  s.onkeydown = (e) => {
    const d = e.key === 'ArrowRight' || e.key === 'ArrowUp' ? 1 : e.key === 'ArrowLeft' || e.key === 'ArrowDown' ? -1 : 0;
    if (!d)
      return;
    e.preventDefault();
    go(cur < 0 ? 0 : cur + d);
  };
  if (ends) {
    add(wrap, el('span', 'val f-sb10', word(0)), s, el('span', 'val f-sb10', word(n - 1)));
    wrap.line = out;
  } else {
    add(wrap, s, out);
  }
  return wrap;
}

export class Settings {
  constructor(app) {
    this.app = app;
    this.pivot = null;
    this.word = 'settings';
    this.host = null;
    this.reset();
    app.on('SCHEMA', (b) => this.schema(b));
    app.on('SETTINGS', (b) => {
      this.values = lines(b.text);
      this.redraw();
    });
    app.on('LIVE', (b) => {
      this.live = lines(b.text);
      this.redraw();
    });
    app.eq.on(() => this.redraw());
    app.on('authed', () => {
      this.syncOn = false;
      this.scrobGet();
      this.redraw();
    });
    app.on('SYNC_VIEW', (b) => this.syncSet(b));
    app.on('WEB_SCROB', (b) => this.scrobSet(b));
    app.on('lost', () => {
      this.reset();
      this.redraw();
    });
    themes.onLook(() => this.redraw());
  }

  reset() {
    this.rev = undefined;
    this.pivots = [];
    this.fresh = new Map();
    this.values = new Map();
    this.live = new Map();
    this.sending = new Map();
    this.gen = (this.gen || 0) + 1;
    this.scrob = null;
    this.lfm = { want: false, asking: false, link: '', gen: 0, err: '' };
    this.lb = { busy: false, err: '', shown: false };
    this.logs = { busy: false, done: false, mb: '', err: '' };
    this.sync = null;
    this.syncOn = false;
    this.syncErr = '';
    this.syncNo = '';
    if (this.lbInput)
      this.lbInput.value = '';
    this.drop();
  }

  drop() {
    this.staged = new Map();
    this.eqStaged = new Map();
    this.syncStaged = new Map();
    this.themeStaged = undefined;
    this.scaleStaged = undefined;
    this.slidesStaged = undefined;
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'settings';
  }

  leave() {
    this.syncWatch(false);
    this.host = null;
  }

  schema(b) {
    if (b.rev !== this.rev) {
      this.rev = b.rev;
      this.fresh = new Map();
    }
    const i = b.pivotIndex || 0;
    let p = this.fresh.get(i);
    if (!p || p.name !== b.pivot) {
      p = { name: b.pivot, rows: [] };
      this.fresh.set(i, p);
    }
    const rows = b.row || [];
    for (let k = 0; k < rows.length; k++)
      p.rows[(b.offset || 0) + k] = rows[k];
    if (b.more)
      return;
    this.fresh.delete(i);
    this.pivots[i] = p;
    if (b.pivotCount !== undefined)
      this.pivots.length = Math.min(this.pivots.length, b.pivotCount);
    this.redraw();
  }

  redraw() {
    if (this.on() && !this.host.querySelector('.slider.drag'))
      this.draw(this.app.shell.cur.args);
  }

  groups() {
    const device = this.pivots.filter(Boolean).map((p) => [p.name, p.name]);
    if (this.scrob && (this.scrob.svc || []).some((r) => r.row !== 'hidden'))
      device.push(['scrobbling', 'scrobbling']);
    if (this.app.hello && (this.app.hello.eqSlot || []).length)
      device.push(['eq', 'eq']);
    if (this.app.hello && this.app.hello.logs)
      device.push(['logs', 'logs']);
    if (this.app.hello && this.app.hello.devSync)
      device.push(['sync', 'device sync']);
    return { software: [['theme', 'theme'], ...(themes.scaleAuto() ? [['general', 'general']] : [])], device };
  }

  subs() {
    return GROUPS.map(([k, label]) => [k, label, () => this.app.shell.go('settings', { group: k })]);
  }

  sub(args) {
    return GROUPS.some(([k]) => k === args.group) ? args.group : GROUPS[0][0];
  }

  render(host, args) {
    this.host = host;
    this.draw(args);
  }

  draw(args) {
    const host = this.host;
    const group = this.sub(args);
    const panes = this.groups()[group];
    const phone = themes.form() === 'phone';
    const cur = panes.some(([k]) => k === args.pane) ? args.pane : phone ? undefined : (panes[0] || [])[0];
    const list = phone && !cur && panes.length > 0;
    const shown = group + ':' + (cur || '');
    const top = this.body && this.shown === shown ? this.body.scrollTop : 0;
    const a = globalThis.document.activeElement;
    const focus = a && host.contains(a) && a.dataset ? a.dataset.key : undefined;
    clear(host);
    const nav = phone && !list ? null : el('nav', 'snav');
    for (const [k, label] of nav ? panes : []) {
      const b = add(el('button', 'sitem ' + (phone ? 'f-sb14' : 'f-b7') + (k === cur ? ' sel' : '')),
        el('span', 'w', label));
      b.setAttribute('role', 'tab');
      b.dataset.key = 'nav:' + k;
      b.onclick = () => (phone ? this.app.shell.go('settings', { group, pane: k }) : this.app.shell.replace({ pane: k }));
      if (k === cur)
        b.appendChild(icon('arrow'));
      nav.appendChild(b);
    }
    const body = list ? null : el('div', 'sbody' + (shown !== this.shown ? ' change' : ''));
    this.shown = shown;
    this.body = body;
    this.syncWatch(cur === 'sync');
    add(host, nav, phone ? null : el('div', 'sdiv'), body, this.buttons());
    if (nav)
      scrollbar(host, nav, { beside: -9, step: ROW });
    if (body) {
      scrollbar(host, body, { beside: 0, step: ROW, line: true });
      if (group === 'software' && cur === 'theme')
        this.theme(body);
      else if (group === 'software' && cur === 'general')
        this.general(body);
      else if (cur === 'eq')
        this.eq(body);
      else if (cur === 'scrobbling')
        this.scrobbling(body);
      else if (cur === 'logs')
        this.logsPane(body);
      else if (cur === 'sync')
        this.syncPane(body);
      else if (cur)
        this.form(body, this.pivots.find((p) => p && p.name === cur));
      else
        body.appendChild(el('div', 'sval f-sb10', 'The device has not sent its settings yet.'));
      body.scrollTop = top;
    }
    const again = focus && [...host.querySelectorAll('[data-key]')].find((x) => x.dataset.key === focus);
    if (again)
      again.focus();
  }

  buttons() {
    const ok = el('button', 'btn big f-b8 press', 'ok');
    const no = el('button', 'btn big f-b8 press', 'cancel');
    ok.dataset.key = 'ok';
    no.dataset.key = 'cancel';
    ok.onclick = () => this.ok();
    no.onclick = () => this.close();
    return add(el('div', 'sbtns'), ok, no);
  }

  pending() {
    return this.staged.size > 0 || this.eqStaged.size > 0 || this.syncStaged.size > 0 || this.themeStaged !== undefined ||
      this.scaleStaged !== undefined || this.slidesStaged !== undefined;
  }

  hold(to, again) {
    if (to === 'settings' || !this.pending())
      return false;
    this.app.shell.dialog((box, close) => {
      box.classList.add('msg');
      const yes = el('button', 'btn big f-b8 press hov', 'yes');
      const no = el('button', 'btn big f-b8 press hov', 'no');
      const stay = el('button', 'btn big f-b8 press hov', 'cancel');
      yes.onclick = () => {
        close();
        this.apply();
        again();
      };
      no.onclick = () => {
        close();
        this.drop();
        again();
      };
      stay.onclick = close;
      add(box, el('div', 'head f-uc21', 'save changes'),
        el('div', 'txt f-sb10', 'You\'re about to leave Settings. Do you want to save your changes?'),
        add(el('div', 'btns'), yes, no, stay));
      stay.focus();
    });
    return true;
  }

  ok() {
    this.apply();
    this.close();
  }

  apply() {
    const sent = new Map([...this.staged].filter(([, v]) => !/[\r\n]/.test(v)));
    const text = [...sent].map(([k, v]) => k + '=' + v + '\n').join('');
    const eqs = [...this.eqStaged];
    const theme = this.themeStaged;
    const scale = this.scaleStaged;
    const slides = this.slidesStaged;
    const gen = this.gen;
    this.syncSend();
    this.drop();
    for (const [k, v] of sent)
      this.sending.set(k, v);
    const back = (done) => {
      for (const [k, v] of sent)
        if (this.sending.get(k) === v)
          this.sending.delete(k);
      if (gen !== this.gen)
        return;
      for (const [k, v] of sent)
        if (!done.has(k) && !this.staged.has(k) && v !== this.values.get(k))
          this.staged.set(k, v);
      this.redraw();
    };
    if (theme !== undefined)
      themes.setPick(theme);
    if (scale !== undefined)
      themes.setScale(scale);
    if (slides !== undefined)
      themes.setSlides(slides);
    if (text)
      this.app.request('SET', { text }).then((rep) => {
        back(new Set([...(rep.kept || []), ...(rep.refused || [])]));
        for (const k of rep.refused || [])
          this.app.fail(this.label(k), { why: 'refused' });
      }, (e) => {
        const no = e.refused || [];
        back(new Set(no));
        for (const k of no)
          this.app.fail(this.label(k), { why: 'refused' });
        if (!no.length)
          this.app.fail('settings', e);
      });
    for (const [slot, f] of eqs)
      this.app.request('EQ_SET', Object.assign({ slot }, f)).catch((e) => this.app.fail('EQ', e));
  }

  close() {
    const sh = this.app.shell;
    this.drop();
    while (sh.history.length && sh.history[sh.history.length - 1].page === 'settings')
      sh.history.pop();
    if (sh.history.length)
      sh.back();
    else
      sh.go('quickplay', {}, false);
  }

  label(key) {
    for (const p of this.pivots)
      for (const r of (p && p.rows) || [])
        if (r && r.key === key)
          return sentence(r.label || key);
    return key;
  }

  form(body, p) {
    let last = null;
    for (const r of p.rows) {
      if (!r)
        continue;
      const box = this.row(r);
      if (last && last.classList.contains('tog') && box.classList.contains('tog'))
        last.append(...box.childNodes);
      else
        body.appendChild(last = box);
    }
  }

  value(r) {
    if (this.staged.has(r.key))
      return this.staged.get(r.key);
    return this.sending.has(r.key) ? this.sending.get(r.key) : this.values.get(r.key);
  }

  row(r) {
    const box = el('div', 'srowbox');
    const label = sentence(r.label || r.key);
    const flags = r.flag || [];
    const values = r.value || [];
    const ro = flags.includes('readOnly');
    const words = r.word || [];
    const v = this.value(r);
    const at = values.indexOf(v);
    const word = (k) => sentence(words[k] || values[k] || '');
    if (r.kind === 'toggle' && !ro) {
      const on = v === values[1];
      box.classList.add('tog');
      add(box, choice('check', label, on, () => this.set(r, on ? values[0] : values[1]), false, r.key), help(r));
      return box;
    }
    if (r.kind === 'action') {
      const b = el('button', 'btn f-b7 press', label);
      b.dataset.key = r.key;
      b.disabled = r.key !== 'rescan';
      b.onclick = () => this.app.request('ACTION', { cmd: 'rescan' }).catch((e) => this.app.fail(label, e));
      box.appendChild(b);
      const live = this.live.get(r.key);
      if (live)
        box.appendChild(el('div', 'sval f-sb10', sentence(live)));
      return box;
    }
    add(box, el('div', 'slabel f-sb14', label), help(r));
    if (r.kind === 'info' || ro) {
      const text = this.live.get(r.key) || (at >= 0 ? word(at) : v || words.map(sentence).join(', '));
      box.appendChild(el('div', 'sval f-sb10', text || ''));
      return box;
    }
    if (r.kind === 'range') {
      const lo = r.min || 0;
      const step = r.step || 1;
      const n = Math.floor(((r.max || 0) - lo) / step) + 1;
      const k = v === undefined || v === '' ? NaN : Math.round((Number(v) - lo) / step);
      const hue = r.key === 'accentHue' ? el('span', 'swatch') : null;
      if (hue)
        hue.hidden = true;
      const val = (i) => String(lo + i * step);
      const shown = hue ? (i) => {
        hue.hidden = false;
        hue.className = 'swatch hue-' + val(i);
      } : null;
      const raw = Number.isFinite(k) && (k < 0 || k >= n) ? String(v) : undefined;
      const sl = slider(n, Number.isFinite(k) ? Math.max(0, k) : k, val, (i) => this.set(r, val(i)), r.key, raw, true,
        shown);
      add(box, sl, hue ? add(el('div', 'sline'), hue, sl.line) : sl.line);
      return box;
    }
    if (r.kind === 'steps') {
      const sl = slider(values.length, at, word, (i) => this.set(r, values[i]), r.key, at < 0 ? v : undefined, true);
      add(box, sl, sl.line);
      return box;
    }
    const opts = el('div', 'opts');
    values.forEach((val, k) => opts.appendChild(choice('radio', word(k), k === at, () => this.set(r, val), false,
      r.key + '=' + val)));
    box.appendChild(opts);
    return box;
  }

  set(r, value) {
    if (value === (this.sending.has(r.key) ? this.sending.get(r.key) : this.values.get(r.key)))
      this.staged.delete(r.key);
    else
      this.staged.set(r.key, value);
    this.redraw();
  }

  eqView(slot) {
    const e = this.app.eq.get(slot);
    const st = this.eqStaged.get(slot);
    if (!e || !st)
      return e;
    const v = Object.assign({}, e, st);
    if (st.graphicKey !== undefined && st.graphicKey !== e.graphicKey && !st.gains)
      v.gains = undefined;
    return v;
  }

  eqStage(slot, extra) {
    const st = Object.assign({}, this.eqStaged.get(slot), extra);
    if (extra.gains)
      delete st.graphicKey;
    if (extra.graphicKey !== undefined)
      delete st.gains;
    this.eqStaged.set(slot, st);
    this.redraw();
  }

  eq(body) {
    let any = false;
    for (const s of (this.app.hello && this.app.hello.eqSlot) || []) {
      const e = this.eqView(s.key);
      if (!e)
        continue;
      any = true;
      const box = el('div', 'srowbox');
      box.appendChild(el('div', 'slabel f-sb14', sentence(s.label || s.key)));
      const send = (extra) => this.eqStage(s.key, extra);
      if (e.on !== undefined)
        box.appendChild(choice('check', 'On', !!e.on, () => send({ on: !e.on }), false, s.key + ':on'));
      if (e.mode !== undefined) {
        const modes = el('div', 'opts');
        for (const m of ['parametric', 'graphic'])
          modes.appendChild(choice('radio', sentence(m), e.mode === m, () => send({ mode: m }), false,
            s.key + ':mode:' + m));
        box.appendChild(modes);
      }
      const graphic = e.mode === 'graphic';
      const names = graphic ? e.graphics : e.profiles;
      const cur = graphic ? e.graphicKey : e.key;
      const opts = el('div', 'opts');
      for (const n of names)
        if (n)
          opts.appendChild(choice('radio', n.name, n.key === cur,
            () => send(graphic ? { graphicKey: n.key } : { key: n.key }), false, s.key + ':profile:' + n.key));
      box.appendChild(opts);
      if (graphic && cur !== 'off' && e.gains && e.gainMin10 !== undefined && e.gainMax10 !== undefined)
        box.appendChild(this.bands(e, send, s.key));
      body.appendChild(box);
    }
    if (!any)
      body.appendChild(el('div', 'sval f-sb10', 'The device has not sent its EQ yet.'));
  }

  bands(e, send, slot) {
    const lo = e.gainMin10;
    const hi = e.gainMax10;
    const bands = e.gains.band || [];
    const out = el('div', 'opts');
    bands.forEach((b, k) => {
      const at = Math.max(0, Math.min(hi, b.gain10 || 0) - lo);
      const set = (i) => send({
        gains: { band: bands.map((x, j) => ({ grid: x.grid, gain10: j === k ? lo + i : x.gain10 || 0 })) },
      });
      const row = slider(hi - lo + 1, at, (i) => gainText(lo + i), set, slot + ':band' + k);
      row.insertBefore(el('span', 'band f-sb12', bandHz(b.grid)), row.firstChild);
      out.appendChild(row);
    });
    return out;
  }

  scrobGet() {
    const gen = this.gen;
    this.app.request('WEB_SCROB_GET').then((b) => {
      if (gen === this.gen)
        this.scrobSet(b);
    }, () => {
      if (gen !== this.gen)
        return;
      this.scrob = null;
      this.redraw();
    });
  }

  scrobSet(b) {
    const l = this.lfm;
    this.scrob = b;
    if (l.link && (b.sign !== 'pending' || b.tokenGen !== l.gen))
      l.link = '';
    if (l.want && (b.sign === 'failed' || b.sign === 'offline')) {
      l.want = false;
      l.err = b.sign === 'offline' ? NO_WIFI : 'Sign in failed';
    } else if (l.want && b.sign !== 'starting' && b.sign !== 'pending') {
      l.want = false;
    }
    if (l.want && b.sign === 'pending' && !l.link && !l.asking)
      this.lfmJoin();
    this.redraw();
  }

  scrobWhy(e, lb) {
    if (e.code === L.E.offline)
      return NO_WIFI;
    if (lb && e.code === L.E.badValue)
      return 'Token not valid';
    if (e.code === L.E.busy)
      return 'Busy, try again';
    return sentence(this.app.why(e));
  }

  lfmJoin() {
    const l = this.lfm;
    const gen = this.gen;
    l.want = true;
    l.asking = true;
    l.err = '';
    this.redraw();
    this.app.request('WEB_SCROB_LASTFM', { start: true }, { unpad: ['link'] }).then((r) => {
      if (gen !== this.gen)
        return;
      l.asking = false;
      if (r.sign === 'pending' && r.link instanceof Uint8Array && r.link.length > LFM_KEY) {
        const s = text(r.link);
        l.link = LFM_AUTH + '?api_key=' + encodeURIComponent(s.slice(0, LFM_KEY)) + '&token=' +
          encodeURIComponent(s.slice(LFM_KEY));
        l.gen = r.tokenGen;
      }
      if (r.link instanceof Uint8Array)
        r.link.fill(0);
      this.redraw();
    }, (e) => {
      if (gen !== this.gen)
        return;
      l.asking = false;
      l.want = false;
      l.err = this.scrobWhy(e, false);
      this.redraw();
    });
  }

  lfmCancel() {
    this.lfm.want = false;
    this.lfm.link = '';
    this.app.request('WEB_SCROB_LASTFM', { start: false }).catch((e) => this.app.fail('Last.fm', e));
  }

  lbSave() {
    const input = this.lbInput;
    const raw = utf8(input.value.trim());
    if (!raw.length || this.lb.busy)
      return;
    const gen = this.gen;
    input.value = '';
    this.lb.busy = true;
    this.lb.shown = false;
    this.lb.err = '';
    const done = this.app.request('WEB_SCROB_LB', { token: raw }, { pad: ['token'] });
    raw.fill(0);
    done.then(() => {
      if (gen !== this.gen)
        return;
      this.lb.busy = false;
      this.redraw();
    }, (e) => {
      if (gen !== this.gen)
        return;
      this.lb.busy = false;
      this.lb.err = this.scrobWhy(e, true);
      this.redraw();
    });
    this.redraw();
  }

  scrobOut(service, name) {
    this.app.request('WEB_SCROB_OUT', { service }).catch((e) => this.app.fail(name, e));
  }

  scrobButton(label, key, fn, off) {
    const b = el('button', 'btn f-b7 press', label);
    b.dataset.key = key;
    b.disabled = !!off;
    b.onclick = fn;
    return b;
  }

  tokenInput() {
    if (!this.lbInput) {
      const input = el('input', 'edit');
      input.type = 'password';
      input.autocomplete = 'off';
      input.spellcheck = false;
      input.setAttribute('autocapitalize', 'off');
      input.id = 'scrob-lbtoken';
      input.dataset.key = 'scrob:lbtoken';
      input.onkeydown = (e) => {
        if (e.key === 'Enter')
          this.lbSave();
      };
      input.oninput = () => this.lbSaveSync();
      this.lbInput = input;
    }
    this.lbInput.type = this.lb.shown ? 'text' : 'password';
    this.lbInput.readOnly = this.lb.busy;
    return this.lbInput;
  }

  lbSaveSync() {
    const b = this.lbSaveBtn;
    if (b)
      b.disabled = this.lb.busy || !this.scrob || !this.scrob.online || !this.lbInput.value.trim();
  }

  scrobbling(body) {
    const st = this.scrob;
    this.lbSaveBtn = null;
    for (const r of (st && st.svc) || []) {
      if (r.row === 'hidden')
        continue;
      const lfm = r.service === 0;
      const name = lfm ? 'Last.fm' : 'ListenBrainz';
      const key = 'scrob:' + (lfm ? 'lfm' : 'lb') + ':';
      const box = el('div', 'srowbox');
      box.appendChild(el('div', 'slabel f-sb14', name));
      const signedOut = r.row === 'signedOut' || r.row === 'again';
      if (r.row !== 'signedOut' && r.row !== 'signingIn') {
        const who = add(el('div', 'sline sacct'), nameParts('slabel f-sb14', r.user || ''));
        if (r.row !== 'phoneUser')
          who.appendChild(this.scrobButton('Sign out', key + 'out', () => this.scrobOut(r.service, name)));
        box.appendChild(who);
      }
      if (SCROB_ROWS.has(r.row))
        box.appendChild(el('div', 'sval f-sb10' + (lfm && signedOut ? ' sgap' : ''), SCROB_ROWS.get(r.row)));
      if (lfm && r.row === 'signingIn') {
        if (this.lfm.link) {
          const a = el('a', 'link', 'Open Last.fm to approve');
          a.href = this.lfm.link;
          a.target = '_blank';
          a.rel = 'noopener noreferrer';
          a.dataset.key = key + 'open';
          box.appendChild(a);
        }
        const btns = el('div', 'sline');
        if (!this.lfm.link && !this.lfm.want)
          btns.appendChild(this.scrobButton('Sign in here', key + 'in', () => this.lfmJoin(), this.lfm.asking));
        btns.appendChild(this.scrobButton('Cancel sign in', key + 'cancel', () => this.lfmCancel()));
        box.appendChild(btns);
      } else if (lfm && signedOut) {
        box.appendChild(this.scrobButton('Sign in', key + 'in', () => this.lfmJoin(), this.lfm.asking || !st.online));
      } else if (signedOut) {
        const label = el('label', 'sval f-sb10', 'User token');
        label.htmlFor = 'scrob-lbtoken';
        const show = choice('check', 'Show token', this.lb.shown, () => {
          this.lb.shown = !this.lb.shown;
          this.redraw();
        }, this.lb.busy, key + 'show');
        this.lbSaveBtn = this.scrobButton('Save', key + 'save', () => this.lbSave(), true);
        add(box, label, add(el('div', 'scol'), this.tokenInput(), show), this.lbSaveBtn);
        this.lbSaveSync();
        if (this.lb.busy)
          box.appendChild(el('div', 'sval f-sb10', 'Checking'));
      }
      const err = lfm ? this.lfm.err : this.lb.err;
      if (signedOut && !st.online)
        box.appendChild(el('div', 'note f-sb10', NO_WIFI));
      else if (signedOut && err)
        box.appendChild(el('div', 'err f-sb10', err));
      body.appendChild(box);
    }
  }

  syncWatch(watch) {
    if (watch === this.syncOn)
      return;
    this.syncOn = watch;
    this.syncErr = '';
    const gen = this.gen;
    this.app.request('SYNC_INFO', { watch }).then((b) => {
      if (gen === this.gen && this.syncOn)
        this.syncSet(b);
    }, (e) => {
      if (gen !== this.gen || !this.syncOn)
        return;
      this.syncErr = sentence(this.app.why(e));
      this.redraw();
      setTimeout(() => {
        if (gen !== this.gen || !this.syncOn || !this.syncErr)
          return;
        this.syncOn = false;
        this.redraw();
      }, SYNC_AGAIN_MS);
    });
  }

  syncSet(b) {
    if (!this.sync || b.noRev < this.sync.noRev)
      this.syncNo = '';
    else if (b.noRev !== this.sync.noRev)
      this.syncNo = sentence(b.no);
    this.sync = b;
    this.syncErr = '';
    this.redraw();
  }

  syncValue(key) {
    if (this.syncStaged.has(key))
      return this.syncStaged.get(key);
    const k = (this.sync.kind || []).find((x) => x.key === key);
    return k ? k.on : this.sync[key];
  }

  syncStage(key, value) {
    this.syncStaged.delete(key);
    if (this.syncValue(key) !== value)
      this.syncStaged.set(key, value);
    this.redraw();
  }

  syncSend() {
    if (!this.syncStaged.size)
      return;
    const f = { add: [], drop: [] };
    for (const [key, v] of this.syncStaged)
      if (key === 'mode' || key === 'removes')
        f[key] = v;
      else
        f[v ? 'add' : 'drop'].push(key);
    if (f.mode)
      f.was = this.sync.mode;
    this.syncNo = '';
    this.app.request('SYNC_CFG', f).catch((e) => this.app.fail('Device sync', e));
  }

  syncPane(body) {
    const s = this.sync;
    if (!s || this.syncErr) {
      body.appendChild(el('div', 'sval f-sb10', this.syncErr || 'Loading'));
      return;
    }
    const named = (s.line || []).some((l) => s.now.startsWith(l.name + ' '));
    const box = add(el('div', 'srowbox'), el('div', 'slabel f-sb14', 'Status'),
      el('div', 'sval f-sb10', named ? s.now : sentence(s.now)));
    for (const l of s.line || [])
      box.appendChild(el('div', 'sval f-sb10', l.name + ': ' + l.text));
    if (s.differ)
      box.appendChild(el('div', 'sval f-sb10', 'Different versions: ' + s.differ));
    if (this.syncNo)
      box.appendChild(el('div', 'err f-sb10', this.syncNo));
    if (s.held || !s.grouped)
      box.appendChild(el('div', 'note f-sb10', s.held ? SYNC_HELD : SYNC_PAIR));
    body.appendChild(box);
    if (!s.grouped)
      return;
    box.appendChild(this.scrobButton('Sync now', 'sync:now', () => this.app.request('SYNC_RUN', { start: true })
      .catch(() => this.app.fail('Device sync', { why: 'did not start' })), !s.goes));
    const mode = this.syncValue('mode');
    const modes = el('div', 'opts');
    if (s.mode === 'match')
      modes.appendChild(el('div', 'sval f-sb10', s.from ? 'Match ' + s.from : 'Match this player'));
    for (const [k, label] of s.mode === 'match' ? [] : SYNC_MODES)
      modes.appendChild(choice('radio', label, k === mode, () => this.syncStage('mode', k), false, 'sync:' + k));
    const moded = add(el('div', 'srowbox'), el('div', 'slabel f-sb14', 'Mode'), modes);
    if (mode === 'same' && this.syncValue('removes'))
      moded.appendChild(el('div', 'note f-sb10', SYNC_SAME));
    body.appendChild(moded);
    const check = (key, label) => choice('check', label, !!this.syncValue(key),
      () => this.syncStage(key, !this.syncValue(key)), false, 'sync:' + key);
    if (mode !== 'fill')
      body.appendChild(add(el('div', 'srowbox tog'), check('removes', 'Also remove on this player')));
    const kinds = el('div', 'opts');
    for (const k of s.kind || [])
      kinds.appendChild(check(k.key, sentence(k.title)));
    body.appendChild(add(el('div', 'srowbox'), el('div', 'slabel f-sb14', 'What to sync'), kinds));
  }

  logsPane(body) {
    const l = this.logs;
    const usb = location.hash === '#usb';
    const box = add(el('div', 'srowbox'), el('div', 'sval f-sb10' + (usb ? ' sgap' : ''), LOGS_IN),
      usb ? null : el('div', 'sval f-sb10 sgap', LOGS_OPEN),
      this.scrobButton('Download logs', 'logs:get', () => this.logsGet(), l.busy));
    if (l.busy)
      box.appendChild(el('div', 'sval f-sb10', 'Downloading, ' + l.mb + ' MB'));
    else if (l.err)
      box.appendChild(el('div', 'err f-sb10', l.err));
    else if (l.done)
      box.appendChild(el('div', 'sval f-sb10', 'Downloaded'));
    body.appendChild(box);
  }

  async logsGet() {
    const l = this.logs;
    if (l.busy)
      return;
    const parts = [];
    let id = 0;
    let at = 0;
    Object.assign(l, { busy: true, done: false, mb: '0.0', err: '' });
    this.redraw();
    try {
      for (let last = false; !last;) {
        const r = await this.app.request('LOGS_GET', { id, at });
        if (l !== this.logs)
          return;
        if (r.at !== at || !r.id || (id && r.id !== id))
          throw new Error('out of order');
        const data = r.data ? r.data.slice() : new Uint8Array(0);
        parts.push(data);
        id = r.id;
        at += data.length;
        last = !!r.last;
        const mb = (at / 1048576).toFixed(1);
        if (mb !== l.mb) {
          l.mb = mb;
          if (this.shown === 'device:logs')
            this.redraw();
        }
      }
      this.logsSave(parts);
      l.done = true;
    } catch (e) {
      l.err = e.code === L.E.busy ? LOGS_BUSY : LOGS_FAILED;
    }
    l.busy = false;
    if (l === this.logs)
      this.redraw();
  }

  logsSave(parts) {
    const d = new Date();
    const n = (v) => String(v).padStart(2, '0');
    const a = el('a');
    a.href = URL.createObjectURL(new Blob(parts, { type: 'application/zip' }));
    a.download = 'funeos-logs-' + this.app.hello.board + '-' + d.getFullYear() + n(d.getMonth() + 1) + n(d.getDate()) +
      '-' + n(d.getHours()) + n(d.getMinutes()) + n(d.getSeconds()) + '.zip';
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), LOGS_KEEP_MS);
  }

  theme(body) {
    const p = this.themeStaged !== undefined ? this.themeStaged : themes.pick();
    const box = el('div', 'srowbox');
    const opts = el('div', 'opts');
    for (const [k, label] of THEMES)
      opts.appendChild(choice('radio', sentence(label), p === k, () => {
        this.themeStaged = k === themes.pick() ? undefined : k;
        this.redraw();
      }, false, 'theme=' + k));
    add(box, el('div', 'slabel f-sb14', 'Theme'), opts,
      el('div', 'note f-sb10', themes.kept() ? 'Kept in this browser.' : 'Kept until this page reloads.'));
    body.appendChild(box);
    const on = this.slidesStaged !== undefined ? this.slidesStaged : themes.slides();
    const show = el('div', 'srowbox');
    add(show, el('div', 'slabel f-sb14', 'Artist slideshow'), choice('check', 'Show artist photos on Now Playing and in the mini player', on, () => {
      this.slidesStaged = !on === themes.slides() ? undefined : !on;
      this.redraw();
    }, false, 'slides'), el('div', 'note f-sb10', themes.slidesKept() ? 'Kept in this browser.' : 'Kept until this page reloads.'));
    body.appendChild(show);
  }

  general(body) {
    const p = this.scaleStaged !== undefined ? this.scaleStaged : themes.scalePick();
    const box = el('div', 'srowbox');
    const opts = el('div', 'opts');
    for (const k of themes.SCALES)
      opts.appendChild(choice('radio', k === 'auto' ? 'Auto (' + themes.scaleAuto() + '%)' : k + '%', p === k, () => {
        this.scaleStaged = k === themes.scalePick() ? undefined : k;
        this.redraw();
      }, false, 'scale=' + k));
    add(box, el('div', 'slabel f-sb14', 'Scale'), opts,
      el('div', 'note f-sb10', themes.scaleKept() ? 'Kept in this browser.' : 'Kept until this page reloads.'));
    body.appendChild(box);
  }
}
