export const KEY = 'funeos-web/theme';
export const PICKS = ['system', 'dark', 'light'];

let held = null;
const seen = new Set();

function store() {
  try {
    return globalThis.localStorage || null;
  } catch (e) {
    return null;
  }
}

export function pick() {
  if (held)
    return held;
  let v = null;
  try {
    const s = store();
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
  return held === null;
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
    const s = store();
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
