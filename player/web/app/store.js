import { hex, unhex } from './bytes.js';

export const VERSION = 2;

export function area() {
  try {
    return globalThis.localStorage || null;
  } catch (e) {
    return null;
  }
}

export function tab() {
  try {
    return globalThis.sessionStorage || null;
  } catch (e) {
    return null;
  }
}

export function key(webId) {
  return 'funeos-web/' + hex(webId);
}

function get(k, s = area()) {
  try {
    return s ? s.getItem(k) : null;
  } catch (e) {
    return null;
  }
}

function put(k, v, s = area()) {
  try {
    if (!s)
      return false;
    s.setItem(k, v);
    return s.getItem(k) === v;
  } catch (e) {
    return false;
  }
}

export function forget(k, s = area()) {
  try {
    if (s)
      s.removeItem(k);
  } catch (e) {
    return false;
  }
  return true;
}

const keyHex = (v) => typeof v === 'string' && /^[0-9a-f]{64}$/.test(v);

export function read(webId) {
  const raw = get(key(webId));
  if (!raw)
    return null;
  let o;
  try {
    o = JSON.parse(raw);
  } catch (e) {
    return null;
  }
  if (!o || o.v !== VERSION || !Number.isInteger(o.tokenId) || o.tokenId <= 0 || !keyHex(o.cur) ||
    (o.next !== null && !keyHex(o.next)))
    return null;
  return {
    tokenId: o.tokenId, cur: unhex(o.cur), next: o.next ? unhex(o.next) : null,
    label: String(o.label || ''), user: String(o.user || ''),
  };
}

export function write(webId, r) {
  return put(key(webId), JSON.stringify({
    v: VERSION, tokenId: r.tokenId, cur: hex(r.cur), next: r.next ? hex(r.next) : null, label: r.label, user: r.user,
  }));
}

export function drop(webId) {
  return forget(key(webId));
}

export function text(k, s) {
  return get(k, s);
}

export function save(k, v, s) {
  return put(k, v, s);
}
