import * as L from '../link.js';
import * as store from '../store.js';

export const VERSION = 1;
export const CAP = 1048576;
const OPEN = new Set(['queued', 'paused', 'active']);

export function key(webId) {
  return store.key(webId) + '/queue';
}

const strs = (v) => (Array.isArray(v) ? v.filter((x) => typeof x === 'string') : []);
const count = (v) => (Number.isSafeInteger(v) && v >= 0 ? v : 0);

function text(q, files, skipped, gone) {
  return JSON.stringify({
    v: VERSION, target: q.target, vfat: !!q.vfat, mkdir: q.mkdir || [], made: q.made || [], skipped,
    card: q.card || null, gone,
    files: files.map((f) => ({
      path: f.path, to: f.to, name: f.name, keep: f.keep || 0, size: f.size, mtime: f.mtime, replace: !!f.replace,
      state: f.state, why: f.why || '', part: !!f.part, good: f.good || 0, ended: !!f.ended,
      restartNext: !!f.restartNext, restarted: !!f.restarted,
    })),
  });
}

export function save(webId, q) {
  const gone = q.gone || { files: 0, bytes: 0 };
  let t = text(q, q.files, q.skipped || [], gone);
  if (t.length * 2 > CAP) {
    const done = q.files.filter((f) => f.state === 'done');
    t = text(q, q.files.filter((f) => OPEN.has(f.state)), [],
      { files: gone.files + done.length, bytes: gone.bytes + done.reduce((n, f) => n + f.size, 0) });
  }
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
  for (const f of files)
    if (!Number.isSafeInteger(f.good) || f.good < 0 || f.good > f.size || f.good % L.C.fileMarkBytes)
      f.good = 0;
  const skipped = Array.isArray(o.skipped) ? o.skipped.filter((s) => s && typeof s.path === 'string') : [];
  const c = o.card;
  const card = c && Number.isFinite(c.total) && Number.isFinite(c.free) ? { total: c.total, free: c.free } : null;
  const g = o.gone || {};
  const gone = { files: count(g.files), bytes: count(g.bytes) };
  return {
    target: o.target, vfat: o.vfat === true, mkdir: strs(o.mkdir), made: strs(o.made), skipped, files, card, gone,
  };
}

export function drop(webId) {
  return store.forget(key(webId));
}

export function rematch(q, dropped) {
  const by = new Map(dropped.files.map((f) => [f.path + '\n' + f.size + '\n' + f.mtime, f]));
  let matched = 0;
  let missing = 0;
  for (const f of q.files) {
    const open = OPEN.has(f.state);
    if (!open && f.state !== 'failed')
      continue;
    const hit = by.get(f.path.normalize('NFC') + '\n' + f.size + '\n' + f.mtime);
    if (hit)
      f.file = hit.file;
    if (!open)
      continue;
    if (hit)
      matched++;
    else
      missing++;
  }
  return { matched, missing };
}
