import { el, add, place } from './dom.js';

const W = 218;
const MARGINS = 2;
const HIDE_MS = 10000;

export function segment(size, total) {
  return Math.max(Math.min(Math.floor((W * Math.max(size, 0)) / Math.max(total, 1)), W - MARGINS), 0);
}

export class MiniGauge {
  constructor(app) {
    this.app = app;
    this.box = document.getElementById('mgauge');
    this.old = el('i', 'old');
    this.fresh = el('i', 'new');
    add(this.box, this.old, this.fresh);
    this.box.hidden = true;
    this.hideT = 0;
    app.uploads.on((b) => this.update(b));
  }

  hide() {
    this.box.hidden = true;
    this.app.shell.say('batch', '');
  }

  update(b) {
    clearTimeout(this.hideT);
    if (!b) {
      this.hide();
      return;
    }
    const t = this.app.uploads.totals();
    const sum = this.app.uploads.sum(t);
    let say = sum;
    if (b.state === 'cancelled')
      say = 'upload cancelled';
    else if (b.state !== 'running' && b.state !== 'done')
      say = sum + ', ' + (b.why || 'upload paused');
    this.app.shell.say('batch', say);
    if (b.card && b.card.total > 0) {
      this.box.hidden = false;
      const k = this.box.clientWidth ? this.box.clientWidth / W : 1;
      place(this.old, null, null, Math.floor(segment(b.card.total - b.card.free, b.card.total) * k));
      place(this.fresh, null, null, Math.floor(segment(t.bytes / 1048576, b.card.total) * k));
    } else {
      this.box.hidden = true;
    }
    if (b.state === 'done' || b.state === 'cancelled')
      this.hideT = setTimeout(() => this.hide(), HIDE_MS);
  }
}
