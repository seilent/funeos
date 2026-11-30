import { el, clear, place, zoom } from './dom.js';

export class Menu {
  constructor(frame) {
    this.frame = frame;
    this.box = el('div', 'menu f-z10 shut');
    this.box.setAttribute('role', 'menu');
    this.shown = false;
    frame.appendChild(this.box);
    addEventListener('pointerdown', (e) => {
      if (this.shown && !this.box.contains(e.target))
        this.close();
    }, true);
    addEventListener('keydown', (e) => {
      if (!this.shown)
        return;
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this.close();
      } else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        e.preventDefault();
        this.step(e.key === 'ArrowDown' ? 1 : -1);
      }
    }, true);
    addEventListener('blur', () => this.close());
  }

  at(e) {
    const r = this.frame.getBoundingClientRect();
    const z = zoom();
    return { x: (e.clientX - r.left) / z, y: (e.clientY - r.top) / z };
  }

  open(e, items, opt = {}) {
    e.preventDefault();
    if (!items.some(Boolean))
      return;
    clear(this.box);
    this.box.style.minWidth = opt.minWidth ? opt.minWidth + 'px' : '';
    let first = null;
    let cur = null;
    items.forEach((it, i) => {
      if (!it)
        return;
      if (it === '-') {
        this.box.appendChild(el('div', 'sep'));
        return;
      }
      const b = el('button', 'item', it[0]);
      b.setAttribute('role', 'menuitem');
      b.disabled = !it[1];
      b.onclick = () => {
        this.close();
        it[1]();
      };
      this.box.appendChild(b);
      if (!b.disabled && !first)
        first = b;
      if (!b.disabled && i === opt.current)
        cur = b;
    });
    this.shown = true;
    this.box.classList.remove('shut');
    const p = this.at(e);
    const w = this.box.offsetWidth;
    const h = this.box.offsetHeight;
    place(this.box, Math.min(p.x, this.frame.clientWidth - w - 2), Math.min(p.y, this.frame.clientHeight - h - 2));
    if (cur || first)
      (cur || first).focus();
  }

  step(d) {
    const all = [...this.box.querySelectorAll('.item:not(:disabled)')];
    if (!all.length)
      return;
    const i = all.indexOf(document.activeElement);
    all[(i + d + all.length) % all.length].focus();
  }

  close() {
    if (!this.shown)
      return;
    this.shown = false;
    if (this.box.contains(document.activeElement))
      document.activeElement.blur();
    this.box.classList.add('shut');
  }
}
