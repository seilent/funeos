import { el, add, clear, icon, setIcon } from './dom.js';
import * as themes from './themes.js';

const IDLE_MS = 5000;
const ESC_MS = 5000;
const BLIND_MS = 500;
const PIV_GAP = 11;
const PIV_ARROWS = 30;
const SUB_GAP = 13;
const VIEW_GAP = 16;
const VIEW_PAD = 16;

export function pivotCut(words, box, gap = PIV_GAP) {
  const full = words.reduce((a, w) => a + w, 0) + gap * Math.max(0, words.length - 1);
  const clip = full > box ? Math.max(0, box - PIV_ARROWS) : 0;
  return { clip, room: clip ? full - clip : 0 };
}

export class Shell {
  constructor() {
    this.frame = document.getElementById('frame');
    this.content = document.getElementById('content');
    this.backBtn = document.getElementById('back');
    this.pivots = document.getElementById('pivots');
    this.pivrow = document.getElementById('pivrow');
    this.subrow = document.getElementById('subrow');
    this.pivOff = 0;
    this.pivBack = el('button', 'pivarrow back');
    this.pivNext = el('button', 'pivarrow next');
    this.pivBack.setAttribute('aria-label', 'Scroll left');
    this.pivNext.setAttribute('aria-label', 'Scroll right');
    this.pivBack.appendChild(icon('pivback'));
    this.pivNext.appendChild(icon('pivnext'));
    this.pivBack.onclick = () => this.pivMove(0);
    this.pivNext.onclick = () => this.pivMove(1);
    add(this.pivots, this.pivBack, this.pivNext);
    this.views = document.getElementById('views');
    this.cuts = [
      this.cutter(this.subrow, this.pivots, 'subcut', 'sub', SUB_GAP, 0),
      this.cutter(this.views, document.getElementById('top'), 'viewcut', 'view', VIEW_GAP, VIEW_PAD),
    ];
    this.labelEl = document.getElementById('label');
    this.overlay = document.getElementById('overlay');
    this.pages = new Map();
    this.order = [];
    this.history = [];
    this.cur = null;
    this.idleT = 0;
    this.lines = new Map();
    this.look = themes.look();
    this.lookers = [];
    this.resizeT = 0;
    themes.refit();
    addEventListener('resize', () => this.resized());
    themes.onScale(() => this.resized());
    themes.onLook((l) => this.relook(l));
    this.backBtn.onclick = () => this.back();
    addEventListener('keydown', (e) => {
      this.wake();
      this.key(e);
    });
    this.frame.addEventListener('mousemove', (e) => this.moved(e));
    this.frame.addEventListener('pointerdown', () => this.wake());
    this.frame.addEventListener('focusin', () => this.wake());
    this.frame.addEventListener('wheel', () => this.wake(), { passive: true });
    this.blind = false;
    this.blindTo = 0;
    for (const name of ['pointerdown', 'click', 'contextmenu'])
      this.frame.addEventListener(name, (e) => this.unseen(e), true);
    this.esc = el('div', 'escnote f-caps14', 'press esc to exit');
    this.frame.appendChild(this.esc);
    document.addEventListener('fullscreenchange', () => this.escNote());
    this.drawBack();
  }

  escNote() {
    clearTimeout(this.escT);
    const on = !!document.fullscreenElement && !!this.cur && this.cur.page === 'nowplaying';
    this.esc.classList.toggle('on', on);
    this.esc.classList.remove('out');
    if (on)
      this.escT = setTimeout(() => this.esc.classList.add('out'), ESC_MS);
  }

  resized() {
    if (this.resizeT)
      return;
    this.resizeT = requestAnimationFrame(() => {
      this.resizeT = 0;
      if (themes.refit() && this.cur) {
        this.render(false);
        return;
      }
      this.cutPivots();
      const p = this.cur && this.pages.get(this.cur.page);
      if (p && p.resized)
        p.resized();
    });
  }

  onLook(fn) {
    this.lookers.push(fn);
    fn(this.look);
  }

  relook(l) {
    this.look = l;
    this.frame.dataset.look = l;
    this.drawBack();
    for (const fn of this.lookers)
      fn(l);
    if (this.cur)
      this.render(false);
  }

  drawBack() {
    this.frame.dataset.look = this.look;
    const dev = document.getElementById('devicon');
    setIcon(dev, dev.classList.contains('drag') ? 'device-drag' : 'device', this.look);
    setIcon(document.getElementById('plicon'), 'playlist', this.look);
    const np = this.look === 'dark' && this.cur && this.cur.page === 'nowplaying';
    this.backBtn.classList.toggle('np', !!np);
    setIcon(this.backBtn, np ? 'back-np' : 'back', this.look);
    this.backBtn.disabled = this.history.length === 0;
  }

  addPage(name, page) {
    this.pages.set(name, page);
    if (page.pivot)
      this.order.push(name);
  }

  go(page, args = {}, remember = true) {
    if (this.held(page, () => this.go(page, args, remember)))
      return;
    if (this.cur && remember) {
      this.history.push(this.cur);
      if (this.history.length > 50)
        this.history.shift();
    }
    const prev = this.cur && this.pages.get(this.cur.page);
    if (prev && prev.leave)
      prev.leave(page);
    this.cur = { page, args };
    this.render(true);
  }

  replace(args) {
    if (!this.cur)
      return;
    this.cur = { page: this.cur.page, args: Object.assign({}, this.cur.args, args) };
    this.render(false);
  }

  back() {
    const h = this.history[this.history.length - 1];
    if (!h || this.held(h.page, () => this.back()))
      return;
    this.history.pop();
    const prev = this.cur && this.pages.get(this.cur.page);
    if (prev && prev.leave)
      prev.leave(h.page);
    this.cur = h;
    this.render(true);
  }

  held(to, again) {
    const p = this.cur && this.pages.get(this.cur.page);
    return !!(p && p.hold && p.hold(to, again));
  }

  key(e) {
    if (this.overlay.classList.contains('on'))
      return;
    const t = (e.target.tagName || '').toLowerCase();
    if (t === 'input' || t === 'textarea' || t === 'select')
      return;
    if (e.key === 'Backspace' || e.key === 'Escape' || (e.altKey && e.key === 'ArrowLeft')) {
      e.preventDefault();
      this.back();
      return;
    }
    const p = this.cur && this.pages.get(this.cur.page);
    if (e.altKey && (e.key === 'ArrowUp' || e.key === 'ArrowDown') && p && p.nudge) {
      e.preventDefault();
      p.nudge(e.key === 'ArrowUp' ? -1 : 1);
    }
  }

  render(entering) {
    const p = this.pages.get(this.cur.page);
    this.frame.dataset.page = this.cur.page;
    if (this.cur.page !== 'nowplaying') {
      clearTimeout(this.escT);
      this.esc.classList.remove('on');
    }
    this.drawPivots();
    this.drawBack();
    clear(this.content);
    const host = el('div', 'page' + (entering ? ' enter' : ''));
    this.content.appendChild(host);
    p.render(host, this.cur.args, entering);
    if (entering)
      this.wake();
  }

  drawPivots() {
    const rows = [this.pivrow, this.subrow, this.views];
    const had = document.activeElement;
    const focus = had && rows.some((r) => r.contains(had)) ? had.dataset.key : undefined;
    clear(this.pivrow);
    clear(this.subrow);
    clear(this.views);
    const cur = this.cur ? this.cur.page : '';
    const p = this.pages.get(cur);
    const solo = p && !p.pivot && p.word ? [p.word] : null;
    for (const name of solo || this.order) {
      const b = el('button', 'piv f-zlc17' + (solo || name === (p && p.pivot) ? ' sel' : ''), solo ? name : this.pages.get(name).pivot);
      b.setAttribute('role', 'tab');
      b.dataset.key = 'p:' + name;
      if (!solo)
        b.onclick = () => this.go(name);
      this.pivrow.appendChild(b);
    }
    if (p && p.subs)
      for (const [key, label, onclick, decorate] of p.subs(this.cur.args)) {
        const b = el('button', 'tab f-uc8' + (key === p.sub(this.cur.args) ? ' sel' : ''), label);
        b.setAttribute('role', 'tab');
        b.dataset.key = 's:' + key;
        b.onclick = onclick;
        if (decorate)
          decorate(b);
        this.subrow.appendChild(b);
      }
    if (p && p.views)
      for (const [key, label, onclick, decorate] of p.views(this.cur.args)) {
        const b = el('button', 'tab f-uc12' + (key === p.view(this.cur.args) ? ' sel' : ''), label);
        b.setAttribute('role', 'tab');
        b.dataset.key = 'v:' + key;
        b.onclick = onclick;
        if (decorate)
          decorate(b);
        this.views.appendChild(b);
      }
    const back = focus && rows.flatMap((r) => [...r.children]).find((b) => b.dataset.key === focus);
    if (back)
      back.focus();
    this.cutPivots();
  }

  cutPivots() {
    const { clip, room } = pivotCut([...this.pivrow.children].map((b) => b.offsetWidth), this.pivots.clientWidth);
    this.pivOff = Math.min(this.pivOff, room);
    this.pivots.classList.toggle('cut', clip > 0);
    this.pivrow.style.width = clip ? clip + 'px' : '';
    for (const b of this.pivrow.children)
      b.style.translate = -this.pivOff + 'px 0';
    this.pivBack.disabled = this.pivOff <= 0;
    this.pivNext.disabled = this.pivOff >= room;
    for (const c of this.cuts)
      this.cutRow(c);
  }

  cutter(row, host, cls, kind, gap, pad) {
    const c = { row, host, cls, gap, pad, off: 0 };
    c.back = el('button', 'pivarrow back ' + kind);
    c.next = el('button', 'pivarrow next ' + kind);
    c.back.setAttribute('aria-label', 'Scroll left');
    c.next.setAttribute('aria-label', 'Scroll right');
    c.back.appendChild(icon('pivback'));
    c.next.appendChild(icon('pivnext'));
    c.back.onclick = () => this.cutMove(c, 0);
    c.next.onclick = () => this.cutMove(c, 1);
    add(host, c.back, c.next);
    return c;
  }

  cutRow(c) {
    const kids = [...c.row.children];
    const words = kids.map((b) => b.offsetWidth - c.pad);
    const { clip, room } = themes.form() === 'phone' ? pivotCut(words, c.row.clientWidth, c.gap) : { clip: 0, room: 0 };
    c.off = Math.min(c.off, room);
    c.host.classList.toggle(c.cls, clip > 0);
    for (const b of kids)
      b.style.translate = c.off ? -c.off + 'px 0' : '';
    c.back.disabled = c.off <= 0;
    c.next.disabled = c.off >= room;
  }

  cutMove(c, end) {
    c.off = end ? Infinity : 0;
    this.cutRow(c);
  }

  pivMove(end) {
    this.pivOff = end ? pivotCut([...this.pivrow.children].map((b) => b.offsetWidth), this.pivots.clientWidth).room : 0;
    this.cutPivots();
  }

  say(key, text) {
    if (text)
      this.lines.set(key, text);
    else
      this.lines.delete(key);
    let last = '';
    for (const t of this.lines.values())
      last = t;
    this.labelEl.textContent = this.lines.get('link') || last;
  }

  moved(e) {
    if (e.clientX === this.mx && e.clientY === this.my)
      return;
    this.mx = e.clientX;
    this.my = e.clientY;
    this.wake();
  }

  hides(t) {
    const c = this.frame.dataset.clips;
    if (c === undefined || (!this.frame.classList.contains('idle') && performance.now() >= this.blindTo))
      return false;
    return !!t.closest('.npinfo, #top, #bottom' + (c === 'all' ? ', .nppanel' : ''));
  }

  unseen(e) {
    if (e.type === 'pointerdown')
      this.blind = this.hides(e.target);
    if (!this.blind || (e.type === 'click' && !e.detail))
      return;
    e.stopPropagation();
    e.preventDefault();
    this.wake();
    if (e.type !== 'pointerdown')
      this.blind = false;
  }

  wake() {
    if (this.frame.classList.contains('idle'))
      this.blindTo = performance.now() + BLIND_MS;
    this.frame.classList.remove('idle');
    clearTimeout(this.idleT);
    if (this.cur && this.cur.page === 'nowplaying' && !this.overlay.classList.contains('on'))
      this.idleT = setTimeout(() => this.frame.classList.add('idle'), IDLE_MS);
  }

  dialog(build, gone) {
    if (this.overlay.classList.contains('wizard')) {
      if (gone)
        gone();
      return () => {};
    }
    const prev = this.gone;
    this.gone = null;
    if (prev)
      prev();
    clear(this.overlay);
    const scrim = el('div', 'scrim');
    const box = el('div', 'dlg');
    add(this.overlay, scrim, box);
    this.overlay.classList.add('on');
    this.wake();
    let open = true;
    const mine = gone || null;
    this.gone = mine;
    const close = () => {
      if (!open)
        return;
      open = false;
      if (this.gone === mine)
        this.gone = null;
      box.classList.add('out');
      setTimeout(() => {
        if (this.overlay.contains(box)) {
          clear(this.overlay);
          this.overlay.classList.remove('on');
        }
      }, 150);
    };
    const dismiss = () => {
      const g = this.gone === mine ? mine : null;
      close();
      if (g)
        g();
    };
    box.tabIndex = -1;
    box.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        dismiss();
      } else if (e.key === 'Tab') {
        const all = [...box.querySelectorAll('button:not(:disabled), input, [tabindex="0"]')];
        if (!all.length)
          return;
        const i = all.indexOf(document.activeElement);
        const j = e.shiftKey ? (i <= 0 ? all.length - 1 : i - 1) : (i < 0 || i === all.length - 1 ? 0 : i + 1);
        e.preventDefault();
        all[j].focus();
      }
    });
    build(box, close);
    if (!box.contains(document.activeElement))
      box.focus();
    return close;
  }
}
