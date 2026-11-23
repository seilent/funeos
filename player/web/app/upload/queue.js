import * as store from '../store.js';

export const VERSION = 1;
export const CAP = 1048576;
const OPEN = new Set(['queued', 'paused', 'active']);

export function key(webId) {
  return store.key(webId) + '/queue';
}

function text(q, files) {
  return JSON.stringify({
    v: VERSION, target: q.target,
    files: files.map((f) => ({
      path: f.path, to: f.to, size: f.size, mtime: f.mtime, replace: !!f.replace, state: f.state,
    })),
  });
}

export function save(webId, q) {
  let t = text(q, q.files);
  if (t.length * 2 > CAP)
    t = text(q, q.files.filter((f) => OPEN.has(f.state)));
  if (t.length * 2 > CAP || !store.save(key(webId), t)) {
    store.forget(key(webId));
    return false;
  }
  return true;
}

export function load(webId) {
  const t = store.text(key(webId));
  if (!t)
    return null;
  let o;
  try {
    o = JSON.parse(t);
  } catch (e) {
    return null;
  }
  if (!o || o.v !== VERSION || typeof o.target !== 'string' || !Array.isArray(o.files))
    return null;
  const files = o.files.filter((f) => f && typeof f.path === 'string' && typeof f.to === 'string' &&
    Number.isFinite(f.size) && Number.isFinite(f.mtime) && typeof f.state === 'string');
  return { target: o.target, files };
}

export function drop(webId) {
  return store.forget(key(webId));
}

export function rematch(q, dropped) {
  const by = new Map(dropped.files.map((f) => [f.path + '\n' + f.size + '\n' + f.mtime, f]));
  let matched = 0;
  let missing = 0;
  for (const f of q.files) {
    if (!OPEN.has(f.state))
      continue;
    const hit = by.get(f.path + '\n' + f.size + '\n' + f.mtime);
    if (hit) {
      f.file = hit.file;
      matched++;
    } else {
      missing++;
    }
  }
  return { matched, missing };
}
