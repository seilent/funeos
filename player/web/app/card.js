import * as L from './link.js';
import { errWord } from './session.js';

const RETRIES = 3;
export const INNER_MAX = L.C.maxPayload - 35;
const STEP = 50;
export const BUSY = {
  hold: 'card not available', card: 'card not available', cardfw: 'card busy',
  mtp: 'files are being copied over USB', moves: 'songs were renamed over USB: unplug the USB cable first',
  usb: 'usb mode changed', download: 'another download is running',
};

const INTERNAL = {
  'card full': 'internal storage full',
  'card read only': 'internal storage read only',
  'card error': 'internal storage error',
  'no card': 'internal storage error',
  'card busy': 'busy',
  [BUSY.moves]: 'songs were renamed over USB: try again',
  'the card changed: try again': 'internal storage changed: try again',
  'bigger than the card': 'bigger than internal storage',
  'a name the card does not take': 'a name internal storage does not take',
  'a character the card does not take': 'a character internal storage does not take',
  'its folder is not on the card': 'its folder is not on internal storage',
  'the card copy does not match this file': 'the copy on internal storage does not match this file',
};

export function word(text, area) {
  return (area && INTERNAL[text]) || text;
}

export function on(app) {
  const f = app.hello ? app.hello.features : undefined;
  return f !== undefined && ((BigInt(f) >> BigInt(L.F.cardFiles)) & 1n) === 1n;
}

export function both(app) {
  return on(app) && app.hello.internal === true;
}

export function own(area) {
  return area ? { internal: true } : {};
}

export async function list(app, dir) {
  for (let tries = 0; ; tries++) {
    const rows = [];
    let rev;
    let at = 0;
    let stale = false;
    for (;;) {
      const body = { dir, offset: at };
      if (rev !== undefined)
        body.rev = rev;
      let r;
      try {
        r = await app.request('CARD_LIST', body);
      } catch (e) {
        if (e.code === L.E.staleRev && at > 0 && tries < RETRIES) {
          stale = true;
          break;
        }
        throw e;
      }
      rev = r.rev;
      const got = r.entry || [];
      rows.push(...got);
      at += got.length;
      if (!r.more || !got.length)
        break;
    }
    if (!stale)
      return { rev, rows };
  }
}

export function storage(app, area) {
  return app.request('STORAGE_GET', own(area));
}

export async function trash(app, area) {
  const rows = [];
  for (;;) {
    const r = await app.request('TRASH_LIST', Object.assign({ offset: rows.length }, own(area)));
    const got = r.entry || [];
    rows.push(...got);
    if (!r.more || !got.length)
      return { rows, total: r.total === undefined ? rows.length : r.total };
  }
}

export function op(app, kind, body, rev) {
  const b = Object.assign({ op: kind }, body);
  if (rev !== undefined)
    b.rev = rev;
  return app.request('CARD_OP', b);
}

function bytes(body) {
  return L.frame(L.msg('CARD_OP').id, L.WANT, 1, L.encode('CARD_OP', body)).length;
}

const stem = (p) => String(p).replace(/\.[^./]*$/, '').toLowerCase();
const under = (a, b) => a === b || a.startsWith(b + '.') || a.startsWith(b + '#');
const kin = (a, b) => under(stem(a), stem(b)) || under(stem(b), stem(a));

export function split(base, key, list, first, most = L.C.fileOpMax) {
  const out = [];
  let cur = Object.assign({}, base, first, { [key]: [] });
  let n = bytes(cur);
  for (const p of list) {
    const add = L.encode('CARD_OP', { [key]: [p] }).length;
    const at = cur[key].length;
    if (at && (at >= L.C.fileOpMax || n + add > INNER_MAX || (at >= most && !kin(p, cur[key][at - 1])))) {
      out.push(cur);
      cur = Object.assign({}, base, { [key]: [] });
      n = bytes(cur);
    }
    cur[key].push(p);
    n += add;
  }
  if (cur[key].length || !out.length)
    out.push(cur);
  return out;
}

export async function ops(app, kind, base, key, list, rev, first, step) {
  const all = { done: 0, failed: 0, failedPath: [], failedWhy: [], dropped: 0, lists: 0 };
  const parts = split(Object.assign({ op: kind }, base), key, list,
    Object.assign({}, first, rev === undefined ? {} : { rev }), step ? STEP : undefined);
  let sent = 0;
  for (const [i, b] of parts.entries()) {
    if (step && parts.length > 1)
      step(sent, list.length);
    sent += b[key].length;
    if (!b[key].length)
      delete b[key];
    let r;
    try {
      r = await app.request('CARD_OP', b);
    } catch (e) {
      e.all = all;
      e.rest = { list: parts.slice(i).flatMap((p) => p[key] || []), rev: i ? undefined : rev };
      throw e;
    }
    for (const k of ['done', 'failed', 'dropped', 'lists'])
      all[k] += r[k] || 0;
    const why = r.failedWhy || [];
    for (const [i, p] of (r.failedPath || []).entries()) {
      all.failedPath.push(p);
      all.failedWhy.push(why[i]);
    }
  }
  return all;
}

export function plan(app, dir, bytes, files, dirs) {
  return app.request('CARD_PLAN', { dir, bytes, files, dirs });
}

export function why(e, area) {
  return word(cardWhy(e), area);
}

function cardWhy(e) {
  if (e.code === L.E.busy && BUSY[e.why])
    return BUSY[e.why];
  if (e.code === L.E.busy && e.why === 'in use')
    return 'in use by the player';
  if (e.code === L.E.refused && e.why === 'locked')
    return 'a name the device keeps for itself';
  if (e.code === L.E.noCard)
    return 'no card';
  if (e.code === L.E.readOnly)
    return 'card read only';
  if (e.code === L.E.staleRev)
    return 'the card changed: try again';
  if (e.code === L.E.exists)
    return (/^exists: .+/.test(e.why || '') ? e.why.slice(8) + ': ' : '') + 'already there';
  if (e.code === L.E.notFound)
    return 'not found';
  if (e.code === L.E.unknown)
    return 'card error';
  return errWord(e);
}

export function size(n) {
  const v = Number(n || 0);
  if (v < 1024)
    return v + ' bytes';
  const u = ['KB', 'MB', 'GB', 'TB'];
  let x = v / 1024;
  let i = 0;
  while (x >= 1024 && i < u.length - 1) {
    x /= 1024;
    i++;
  }
  return (x >= 100 ? Math.round(x) : Math.round(x * 10) / 10) + ' ' + u[i];
}
