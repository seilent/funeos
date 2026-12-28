import { area, save, forget } from '../store.js';

export const KEY = 'funeos-web/theme';
export const PICKS = ['system', 'dark', 'light'];
export const SCALE_KEY = 'funeos-web/scale';
export const SCALES = ['auto', '100', '125', '150', '175', '200'];
const SLIDES_KEY = 'funeos-web/slideshow';
const PROBE = 'funeos-web/probe';
const PHONE_W = 734;

let held = null;
let heldScale = null;
let heldSlides = null;
const seen = new Set();
const scaled = new Set();
const slid = new Set();
const keeps = save(PROBE, '1') && forget(PROBE);

export function pick() {
  if (held)
    return held;
  let v = null;
  try {
    const s = area();
    v = s ? s.getItem(KEY) : null;
  } catch (e) {
    v = null;
  }
  return PICKS.includes(v) ? v : 'system';
}

export function look() {
  const p = pick();
  if (p !== 'system')
    return p;
  return globalThis.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light';
}

export function kept() {
  return held === null && keeps;
}

function apply() {
  const p = pick();
  const root = globalThis.document.documentElement;
  if (p === 'system')
    root.removeAttribute('data-theme');
  else
    root.setAttribute('data-theme', p);
  const l = look();
  for (const fn of seen)
    fn(l);
}

export function setPick(p) {
  const v = PICKS.includes(p) ? p : 'system';
  try {
    const s = area();
    if (!s)
      throw new Error('no store');
    s.setItem(KEY, v);
    held = null;
  } catch (e) {
    held = v;
  }
  apply();
}

export function onLook(fn) {
  seen.add(fn);
}

export function watch() {
  globalThis.matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
    if (pick() === 'system')
      apply();
  });
  apply();
}

export function scalePick() {
  if (heldScale)
    return heldScale;
  let v = null;
  try {
    const s = area();
    v = s ? s.getItem(SCALE_KEY) : null;
  } catch (e) {
    v = null;
  }
  return SCALES.includes(v) ? v : 'auto';
}

export function scaleAuto() {
  return globalThis.document.documentElement.getAttribute('data-scale-auto');
}

export function scaleKept() {
  return heldScale === null && keeps;
}

export function slides() {
  if (heldSlides !== null)
    return heldSlides;
  try {
    const s = area();
    return !s || s.getItem(SLIDES_KEY) !== 'off';
  } catch (e) {
    return true;
  }
}

export function slidesKept() {
  return heldSlides === null && keeps;
}

export function setSlides(on) {
  heldSlides = save(SLIDES_KEY, on ? 'on' : 'off') ? null : on;
  for (const fn of slid)
    fn();
}

export function onSlides(fn) {
  slid.add(fn);
}

export function setScale(p) {
  const v = SCALES.includes(p) ? p : 'auto';
  try {
    const s = area();
    if (!s)
      throw new Error('no store');
    s.setItem(SCALE_KEY, v);
    heldScale = null;
  } catch (e) {
    heldScale = v;
  }
  globalThis.document.documentElement.setAttribute('data-scale', v === 'auto' ? scaleAuto() : v);
  for (const fn of scaled)
    fn();
}

export function onScale(fn) {
  scaled.add(fn);
}

export function form() {
  return globalThis.document.documentElement.getAttribute('data-form') === 'phone' ? 'phone' : 'desktop';
}

export function refit() {
  const root = globalThis.document.documentElement;
  const was = form();
  if (globalThis.innerWidth * 100 / (Number(root.getAttribute('data-scale')) || 100) < PHONE_W)
    root.setAttribute('data-form', 'phone');
  else
    root.removeAttribute('data-form');
  return form() !== was;
}
