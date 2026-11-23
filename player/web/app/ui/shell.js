import { el, add, clear, icon, setIcon } from './dom.js';
import * as themes from './themes.js';

const IDLE_MS = 5000;
const PIV_GAP = 11;
const PIV_ARROWS = 30;

export function pivotCut(words, box) {
  const full = words.reduce((a, w) => a + w, 0) + PIV_GAP * Math.max(0, words.length - 1);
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
    addEventListener('resize', () => this.resized());
    themes.onLook((l) => this.relook(l));
    this.backBtn.onclick = () => this.back();
    addEventListener('keydown', (e) => this.key(e));
    this.frame.addEventListener('mousemove', () => this.wake());
    this.drawBack();
  }

  resized() {
    if (this.resizeT)
      return;
    this.resizeT = requestAnimationFrame(() => {
      this.resizeT = 0;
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
      prev.leave();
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
      prev.leave();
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
    }
  }

  render(entering) {
    const p = this.pages.get(this.cur.page);
    this.frame.dataset.page = this.cur.page;
    this.drawPivots();
    this.drawBack();
    clear(this.content);
    const host = el('div', 'page' + (entering ? ' enter' : ''));
    this.content.appendChild(host);
    p.render(host, this.cur.args, entering);
    this.wake();
  }

  drawPivots() {
    clear(this.pivrow);
    clear(this.subrow);
    clear(this.views);
    const cur = this.cur ? this.cur.page : '';
    const p = this.pages.get(cur);
    for (const name of this.order) {
      const q = this.pages.get(name);
      const b = el('button', 'piv f-zlc17' + (name === (p && p.pivot) ? ' sel' : ''), q.pivot);
      b.setAttribute('role', 'tab');
      b.onclick = () => this.go(name);
      this.pivrow.appendChild(b);
    }
    if (p && p.subs)
      for (const [key, label, onclick] of p.subs(this.cur.args)) {
        const b = el('button', 'tab f-uc8' + (key === p.sub(this.cur.args) ? ' sel' : ''), label);
        b.setAttribute('role', 'tab');
        b.onclick = onclick;
        this.subrow.appendChild(b);
      }
    if (p && p.views)
      for (const [key, label, onclick] of p.views(this.cur.args)) {
        const b = el('button', 'tab f-uc12' + (key === p.view(this.cur.args) ? ' sel' : ''), label);
        b.setAttribute('role', 'tab');
        b.onclick = onclick;
        this.views.appendChild(b);
      }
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
    this.labelEl.textContent = last;
  }

  wake() {
    this.frame.classList.remove('idle');
    clearTimeout(this.idleT);
    if (this.cur && this.cur.page === 'nowplaying' && !this.overlay.classList.contains('on'))
      this.idleT = setTimeout(() => this.frame.classList.add('idle'), IDLE_MS);
  }

  dialog(build) {
    if (this.overlay.classList.contains('wizard'))
      return () => {};
    clear(this.overlay);
    const scrim = el('div', 'scrim');
    const box = el('div', 'dlg');
    add(this.overlay, scrim, box);
    this.overlay.classList.add('on');
    this.wake();
    let open = true;
    const close = () => {
      if (!open)
        return;
      open = false;
      box.classList.add('out');
      setTimeout(() => {
        if (this.overlay.contains(box)) {
          clear(this.overlay);
          this.overlay.classList.remove('on');
        }
      }, 150);
    };
    box.tabIndex = -1;
    box.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        close();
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
