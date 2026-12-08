import { el, add, place, icon, zoom } from './dom.js';

export const ROW = 26;
export const TALL = 55;
const TRACK = 12;
const THUMB_MIN = 29;
const LINE = 10;

export function head(host, x, y, count, noun, sort) {
  const h = el('div', 'chead f-caps8');
  place(h, x, y);
  const word = count === 1 ? noun.replace(/s$/, '') : noun;
  add(h, el('span', 'n', (count === null ? '' : count + ' ') + word), sort ? el('span', 'sort', ' ' + sort) : null);
  host.appendChild(h);
  return h;
}

export function pair(title, sub) {
  const p = el('div', 'pair');
  for (const [cls, text] of [['tt f-sb14', title], ['ta f-caps8', sub]]) {
    const d = el('div', cls, text);
    d.dir = 'auto';
    p.appendChild(d);
  }
  return p;
}

export function divider(host, x, y0, y1, kind) {
  const d = el('div', 'vline' + (kind ? ' ' + kind : ''));
  place(d, x, y0, null, y1 - y0);
  host.appendChild(d);
  return d;
}

export function scrollbar(host, sc, o) {
  const across = !!o.across;
  const bar = el('div', across ? 'sbar across fit' : 'sbar fit');
  const up = add(el('i', across ? 'lf' : 'up'), icon(across ? 'sbar-lf' : 'sbar-up'));
  const dn = add(el('i', across ? 'rt' : 'dn'), icon(across ? 'sbar-rt' : 'sbar-dn'));
  const th = el('b');
  add(bar, up, th, dn);
  const line = o.line ? el('div', across ? 'hline fit' : 'vline track fit') : null;
  const pos = across ? 'scrollLeft' : 'scrollTop';
  const full = across ? 'scrollWidth' : 'scrollHeight';
  const seen = across ? 'clientWidth' : 'clientHeight';
  let span = 0;
  let first = true;
  const lay = () => {
    const g = o.beside === undefined ? o : across
      ? { at: sc.offsetTop + sc.offsetHeight + o.beside, from: sc.offsetLeft, to: sc.offsetLeft + sc.offsetWidth }
      : { at: sc.offsetLeft + sc.offsetWidth + o.beside, from: sc.offsetTop, to: sc.offsetTop + sc.offsetHeight };
    span = g.to - g.from;
    if (across)
      place(bar, g.from, g.at, span);
    else
      place(bar, g.at, g.from, null, span);
    if (line && across)
      place(line, g.from, g.at + LINE, span);
    else if (line)
      place(line, g.at + LINE, g.from, null, span);
  };
  const sync = () => {
    if (o.beside !== undefined)
      lay();
    const max = sc[full] - sc[seen];
    const fit = !(max > 0);
    if (first) {
      first = false;
      for (const n of [bar, line])
        if (n) {
          n.classList.add('snap');
          n.classList.toggle('fit', fit);
          void n.offsetWidth;
          n.classList.remove('snap');
        }
    } else {
      bar.classList.toggle('fit', fit);
      if (line)
        line.classList.toggle('fit', fit);
    }
    if (fit)
      return;
    const room = span - 2 * TRACK;
    const n = Math.max(THUMB_MIN, Math.round(room * sc[seen] / sc[full]));
    const off = TRACK + Math.round((room - n) * sc[pos] / max);
    if (across)
      place(th, off, null, n);
    else
      place(th, null, off, null, n);
  };
  up.onclick = () => {
    sc[pos] -= o.step;
  };
  dn.onclick = () => {
    sc[pos] += o.step;
  };
  bar.onpointerdown = (e) => {
    if (e.target !== bar)
      return;
    const r = bar.getBoundingClientRect();
    const at = (across ? e.clientX - r.left : e.clientY - r.top) / zoom();
    sc[pos] += (at < (across ? th.offsetLeft : th.offsetTop) ? -1 : 1) * sc[seen];
  };
  th.onpointerdown = (e) => {
    e.preventDefault();
    const c = across ? e.clientX : e.clientY;
    const z = zoom();
    const top = sc[pos];
    const max = sc[full] - sc[seen];
    const free = span - 2 * TRACK - (across ? th.offsetWidth : th.offsetHeight);
    const move = (ev) => {
      sc[pos] = top + ((across ? ev.clientX : ev.clientY) - c) / z * max / Math.max(1, free);
    };
    const up2 = () => {
      removeEventListener('pointermove', move);
      removeEventListener('pointerup', up2);
      removeEventListener('pointercancel', up2);
    };
    addEventListener('pointermove', move);
    addEventListener('pointerup', up2);
    addEventListener('pointercancel', up2);
  };
  sc.addEventListener('scroll', sync);
  lay();
  add(host, line, bar);
  if (o.beside !== undefined) {
    sc.classList.add('zscroll');
    let asked = false;
    const later = () => {
      if (asked)
        return;
      asked = true;
      requestAnimationFrame(() => {
        asked = false;
        sync();
      });
    };
    new ResizeObserver(later).observe(sc);
    new MutationObserver(later).observe(sc, { childList: true, subtree: true, characterData: true });
  }
  requestAnimationFrame(sync);
  return sync;
}

export function vlist(host, o) {
  const pad = o.pad || 0;
  const pitch = o.pitch || ROW;
  const sc = el('div', 'vlist' + (o.cls ? ' ' + o.cls : '') + (o.hbar ? ' across' : ''));
  sc.pitch = pitch;
  place(sc, o.x, o.y, o.w, o.h);
  const inner = el('div', 'vin');
  if (o.inner)
    place(inner, null, null, o.inner);
  sc.appendChild(inner);
  const shown = new Map();
  let count = 0;
  let tops = null;
  const syncs = [];
  const top = (i) => (tops ? tops[i] : pad + i * pitch);
  const index = (y) => {
    if (!tops)
      return Math.floor((y - pad) / pitch);
    let lo = 0;
    let hi = count;
    while (lo < hi) {
      const m = (lo + hi + 1) >> 1;
      if (tops[m] <= y)
        lo = m;
      else
        hi = m - 1;
    }
    return lo;
  };
  const paint = () => {
    const a = Math.max(0, index(sc.scrollTop) - 4);
    const b = Math.min(count, index(sc.scrollTop + o.h) + 5);
    for (const [i, r] of shown)
      if (i < a || i >= b) {
        r.remove();
        shown.delete(i);
      }
    for (let i = a; i < b; i++) {
      if (shown.has(i))
        continue;
      const r = o.row(i);
      place(r, null, top(i));
      inner.appendChild(r);
      shown.set(i, r);
    }
  };
  sc.addEventListener('scroll', paint);
  host.appendChild(sc);
  if (o.bar !== undefined && o.bar !== null)
    syncs.push(scrollbar(host, sc, { at: o.bar, from: o.barFrom || o.y, to: o.barEnd || o.y + o.h, step: pitch, line: !!o.line }));
  if (o.hbar)
    syncs.push(scrollbar(host, sc, { at: o.hbar.y, from: o.x, to: o.hbar.x1, step: ROW, across: true, line: true }));
  sc.resize = (n) => {
    count = n;
    if (o.size) {
      tops = [pad];
      for (let i = 0; i < n; i++)
        tops.push(tops[i] + o.size(i));
    }
    place(inner, null, null, null, top(n));
    sc.repaint();
  };
  sc.repaint = () => {
    for (const r of shown.values())
      r.remove();
    shown.clear();
    paint();
    for (const s of syncs)
      s();
  };
  sc.resize(o.count || 0);
  return sc;
}

export function keyed(row, move) {
  row.tabIndex = 0;
  row.addEventListener('keydown', (e) => {
    if (e.altKey)
      return;
    if (move && ['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].includes(e.key)) {
      e.preventDefault();
      move(e.key);
    } else if (e.key === 'Enter' && row.ondblclick) {
      e.preventDefault();
      row.ondblclick(e);
    } else if (e.key === ' ' && row.onclick) {
      e.preventDefault();
      const fk = row.dataset.fk;
      const top = row.style.top;
      const inner = row.parentNode;
      const scope = row.closest('#content, #overlay') || document;
      row.onclick(e);
      const again = fk !== undefined ? [...scope.querySelectorAll('[data-fk]')].find((x) => x.dataset.fk === fk)
        : inner && [...inner.children].find((x) => x.style.top === top);
      if (again)
        again.focus();
    } else if ((e.key === 'ContextMenu' || (e.shiftKey && e.key === 'F10')) && row.oncontextmenu) {
      e.preventDefault();
      const r = row.getBoundingClientRect();
      row.oncontextmenu({ clientX: r.left + 20 * zoom(), clientY: r.bottom, preventDefault: () => {} });
    } else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      e.preventDefault();
      const inner = row.parentNode;
      if (!inner)
        return;
      const d = e.key === 'ArrowDown' ? 1 : -1;
      const kids = [...inner.children];
      const ok = (x) => x && x.tabIndex >= 0;
      if (!row.style.top) {
        let k = kids.indexOf(row) + d;
        while (kids[k] && !ok(kids[k]))
          k += d;
        if (kids[k])
          kids[k].focus();
        return;
      }
      const sc = inner.parentNode;
      if (!sc)
        return;
      const at = (x) => parseFloat(x.style.top) || 0;
      const rows = () => [...inner.children].filter((x) => x.style.top).sort((x, y) => (at(x) - at(y)) * d);
      let from = at(row);
      let next;
      for (;;) {
        next = rows().find((x) => (at(x) - from) * d > 0);
        if (!next)
          break;
        const want = at(next);
        const tall = sc.pitch || ROW;
        if (want < sc.scrollTop || want + tall > sc.scrollTop + sc.clientHeight) {
          sc.scrollTop = want < sc.scrollTop ? want : want + tall - sc.clientHeight;
          if (sc.repaint)
            sc.repaint();
          next = [...inner.children].find((x) => x.style.top && Math.abs(at(x) - want) < 1);
        }
        if (!next || ok(next))
          break;
        from = want;
      }
      if (next)
        next.focus();
    }
  });
  return row;
}
