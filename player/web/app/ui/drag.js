import { el, icon } from './dom.js';

const HOLD_MS = 700;
const KIND = 'application/x-funeos';

export class Drag {
  constructor(frame) {
    this.frame = frame;
    this.cur = null;
    this.hover = null;
    this.seen = 0;
    this.ghost = el('div', 'ghost f-b10');
    this.label = el('span');
    this.ghost.appendChild(icon('drag-ghost'));
    this.ghost.appendChild(this.label);
    frame.appendChild(this.ghost);
    this.onExt = null;
    addEventListener('dragenter', (e) => {
      if (this.ctx(e).ext && !frame.classList.contains('drag-ext')) {
        frame.classList.add('drag-ext');
        if (this.onExt)
          this.onExt(true);
      }
    }, true);
    addEventListener('dragover', (e) => {
      this.clear();
      e.preventDefault();
      e.dataTransfer.dropEffect = 'none';
    });
    addEventListener('drop', (e) => {
      e.preventDefault();
      this.end();
    });
    addEventListener('dragleave', (e) => {
      if (!e.relatedTarget)
        this.end();
    });
    document.addEventListener('dragend', () => this.end());
    setInterval(() => {
      if (this.hover && performance.now() - this.seen > HOLD_MS)
        this.clear();
    }, 100);
    this.touch = false;
    addEventListener('pointerdown', (e) => this.press(e), true);
    addEventListener('dragstart', (e) => {
      if (this.touch) {
        e.preventDefault();
        e.stopPropagation();
      }
    }, true);
  }

  press(e) {
    this.touch = e.pointerType === 'touch';
    const n = this.touch ? e.target.closest('[draggable="true"]') : null;
    if (!n)
      return;
    n.draggable = false;
    const back = (ev) => {
      if (ev.pointerId !== e.pointerId)
        return;
      n.draggable = true;
      removeEventListener('pointerup', back, true);
      removeEventListener('pointercancel', back, true);
    };
    addEventListener('pointerup', back, true);
    addEventListener('pointercancel', back, true);
  }

  ctx(e) {
    const types = e.dataTransfer ? [...e.dataTransfer.types] : [];
    const inside = types.includes(KIND);
    return { e, ext: !inside && types.includes('Files'), drag: inside ? this.cur : null };
  }

  begin(e, what, label) {
    e.stopPropagation();
    this.cur = what;
    e.dataTransfer.setData(KIND, what.kind);
    e.dataTransfer.setData('text/plain', label);
    e.dataTransfer.effectAllowed = 'move';
    this.label.textContent = label;
    e.dataTransfer.setDragImage(this.ghost, 10, 17);
    this.frame.classList.add('drag-' + what.kind);
  }

  end() {
    const ext = this.frame.classList.contains('drag-ext');
    this.cur = null;
    this.frame.classList.remove('drag-ext', 'drag-files', 'drag-tracks', 'drag-rows');
    this.clear();
    if (ext && this.onExt)
      this.onExt(false);
  }

  set(node, cls) {
    this.seen = performance.now();
    if (this.hover === node)
      return;
    this.clear();
    this.hover = node;
    node.classList.add(cls);
  }

  clear() {
    if (this.hover)
      this.hover.classList.remove('dropok', 'droparea', 'mark-up', 'mark-down');
    this.hover = null;
  }

  rows(node, list, from, label, move, track) {
    node.draggable = true;
    node.addEventListener('dragstart', (e) => this.begin(e, { kind: 'rows', list, from, track }, label));
    this.target(node, {
      cls: (c) => (c.drag.from > from ? 'mark-up' : 'mark-down'),
      accept: (c) => !!c.drag && c.drag.kind === 'rows' && c.drag.list === list && c.drag.from !== from,
      drop: (c) => move(c.drag.from, from),
    });
  }

  target(node, spec) {
    const take = (e) => {
      const c = this.ctx(e);
      return spec.accept(c) ? c : null;
    };
    node.addEventListener('dragenter', (e) => {
      if (take(e)) {
        e.preventDefault();
        e.stopPropagation();
      }
    });
    node.addEventListener('dragover', (e) => {
      const c = take(e);
      if (!c)
        return;
      e.preventDefault();
      e.stopPropagation();
      e.dataTransfer.dropEffect = c.ext ? 'copy' : 'move';
      this.set(node, spec.cls ? spec.cls(c) : spec.area ? 'droparea' : 'dropok');
    });
    node.addEventListener('drop', (e) => {
      const c = take(e);
      if (!c)
        return;
      e.preventDefault();
      e.stopPropagation();
      this.clear();
      spec.drop(c);
      this.end();
    });
  }
}
