import { Sha256, sha256 } from './sha256.js';
import { utf8 } from '../bytes.js';

const bytes = (x) => typeof x === 'string' ? utf8(x) : x;

export class Hmac {
  constructor(key) {
    const raw = bytes(key);
    const k = raw.length > 64 ? sha256(raw) : raw;
    const pad = new Uint8Array(64);
    pad.set(k);
    if (k !== raw)
      k.fill(0);
    for (let i = 0; i < 64; i++)
      pad[i] ^= 0x36;
    this.inner = new Sha256().update(pad);
    for (let i = 0; i < 64; i++)
      pad[i] ^= 0x36 ^ 0x5c;
    this.outer = new Sha256().update(pad);
    pad.fill(0);
  }

  wipe() {
    this.inner.wipe();
    this.outer.wipe();
  }

  mac(...parts) {
    const s = this.inner.copy();
    for (const p of parts)
      s.update(bytes(p));
    return this.outer.copy().update(s.digest()).digest();
  }
}

export function hmac(key, ...parts) {
  return new Hmac(key).mac(...parts);
}

export function expand(prk, info, n) {
  const h = new Hmac(prk);
  const out = new Uint8Array(n);
  let t = new Uint8Array(0);
  for (let i = 1, at = 0; at < n; i++) {
    t = h.mac(t, bytes(info), Uint8Array.of(i));
    out.set(t.subarray(0, Math.min(32, n - at)), at);
    at += 32;
  }
  return out;
}

export function hkdf(salt, ikm, info, n) {
  const prk = hmac(salt && salt.length ? salt : new Uint8Array(32), ikm);
  const out = expand(prk, info, n);
  prk.fill(0);
  return out;
}
