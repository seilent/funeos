import { compress, words } from './sha256.js';
import { Hmac } from './hmac.js';

const SLICE = 4096;

function state(s) {
  return Int32Array.from(s.h);
}

function run(inner, outer, u, w, h, n, acc) {
  for (let r = 0; r < n; r++) {
    h.set(inner);
    for (let i = 0; i < 8; i++)
      w[i] = u[i];
    w[8] = 0x80000000 | 0;
    for (let i = 9; i < 15; i++)
      w[i] = 0;
    w[15] = 768;
    compress(h, w);
    for (let i = 0; i < 8; i++)
      w[i] = h[i];
    w[8] = 0x80000000 | 0;
    for (let i = 9; i < 15; i++)
      w[i] = 0;
    w[15] = 768;
    h.set(outer);
    compress(h, w);
    for (let i = 0; i < 8; i++) {
      u[i] = h[i];
      acc[i] ^= h[i];
    }
  }
}

function setup(password, salt, block) {
  const hm = new Hmac(password);
  const u1 = hm.mac(salt, Uint8Array.of(block >>> 24, block >>> 16 & 255, block >>> 8 & 255, block & 255));
  const u = new Int32Array(8);
  for (let i = 0; i < 8; i++)
    u[i] = u1[4 * i] << 24 | u1[4 * i + 1] << 16 | u1[4 * i + 2] << 8 | u1[4 * i + 3];
  u1.fill(0);
  return { inner: state(hm.inner), outer: state(hm.outer), u, acc: Int32Array.from(u) };
}

export function pbkdf2(password, salt, iterations, n) {
  const out = new Uint8Array(n);
  const w = new Int32Array(64);
  const h = new Int32Array(8);
  const blk = new Uint8Array(32);
  for (let b = 1, at = 0; at < n; b++, at += 32) {
    const s = setup(password, salt, b);
    run(s.inner, s.outer, s.u, w, h, iterations - 1, s.acc);
    words(s.acc, blk, 0);
    out.set(blk.subarray(0, Math.min(32, n - at)), at);
  }
  blk.fill(0);
  return out;
}

export function pbkdf2Slices(password, salt, iterations, step) {
  return new Promise((resolve) => {
    const s = setup(password, salt, 1);
    const w = new Int32Array(64);
    const h = new Int32Array(8);
    let left = iterations - 1;
    const go = () => {
      const k = Math.min(SLICE, left);
      run(s.inner, s.outer, s.u, w, h, k, s.acc);
      left -= k;
      if (step)
        step(1 - left / iterations);
      if (left > 0) {
        setTimeout(go, 0);
        return;
      }
      const out = new Uint8Array(32);
      words(s.acc, out, 0);
      s.u.fill(0);
      s.acc.fill(0);
      s.inner.fill(0);
      s.outer.fill(0);
      resolve(out);
    };
    setTimeout(go, 0);
  });
}
