import { icons } from '../icons.js';

const SVG = 'http://www.w3.org/2000/svg';

export function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls)
    e.className = cls;
  if (text !== undefined && text !== null)
    e.textContent = text;
  return e;
}

export function add(parent, ...kids) {
  for (const k of kids)
    if (k)
      parent.appendChild(k);
  return parent;
}

export function clear(node) {
  while (node.firstChild)
    node.removeChild(node.firstChild);
  return node;
}

export function place(node, x, y, w, h) {
  if (x !== undefined && x !== null)
    node.style.left = x + 'px';
  if (y !== undefined && y !== null)
    node.style.top = y + 'px';
  if (w !== undefined && w !== null)
    node.style.width = w + 'px';
  if (h !== undefined && h !== null)
    node.style.height = h + 'px';
  return node;
}

export function zoom() {
  const f = document.getElementById('frame');
  return f && f.offsetWidth ? f.getBoundingClientRect().width / f.offsetWidth : 1;
}

function part(spec) {
  const [tag, attrs, kids] = spec;
  const n = document.createElementNS(SVG, tag);
  for (const [k, v] of Object.entries(attrs))
    n.setAttribute(k, v);
  for (const k of kids)
    n.appendChild(part(k));
  return n;
}

export function icon(name, look) {
  const i = icons[name + '.' + look] || icons[name];
  if (!i)
    throw new Error('no icon ' + name);
  const s = document.createElementNS(SVG, 'svg');
  s.setAttribute('width', i.w);
  s.setAttribute('height', i.h);
  s.setAttribute('viewBox', i.view);
  s.setAttribute('aria-hidden', 'true');
  for (const p of i.parts)
    s.appendChild(part(p));
  return s;
}

export function noart(box) {
  const n = el('div', 'noart');
  n.appendChild(icon('fune'));
  clear(box).appendChild(n);
  return box;
}

export function setIcon(host, name, look) {
  clear(host).appendChild(icon(name, look));
}
