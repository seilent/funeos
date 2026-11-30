import * as E from './p256.js';
import { sha256 } from './sha256.js';
import { hmac, hkdf, expand } from './hmac.js';
import { pbkdf2Slices } from './pbkdf2.js';
import { toBe, mod } from './bigint.js';
import { utf8, concat, le, random } from '../bytes.js';

export const M = E.decode(Uint8Array.from([0x02, 0x88, 0x6e, 0x2f, 0x97, 0xac, 0xe4, 0x6e, 0x55, 0xba, 0x9d, 0xd7, 0x24,
  0x25, 0x79, 0xf2, 0x99, 0x3b, 0x64, 0xe1, 0x6e, 0xf3, 0xdc, 0xab, 0x95, 0xaf, 0xd4, 0x97, 0x33, 0x3d, 0x8f, 0xa1, 0x2f]));
export const N = E.decode(Uint8Array.from([0x03, 0xd8, 0xbb, 0xd6, 0xc6, 0x39, 0xc6, 0x29, 0x37, 0xb0, 0x4d, 0x99, 0x7f,
  0x38, 0xc3, 0x77, 0x07, 0x19, 0xc6, 0x29, 0xd7, 0x01, 0x4d, 0x49, 0xa2, 0x4b, 0x4f, 0x98, 0xba, 0xa1, 0x29, 0x2b, 0x49]));
export const CONTEXT = 'funeos-web login 1';

const field = (b) => concat(le(b.length, 8), b);

export function input(password, user, webId) {
  return concat(field(utf8(password.normalize('NFC'))), field(utf8(user)), field(webId));
}

export function stretch(prk) {
  const w = expand(prk, 'funeos-web w 1', 80);
  const w0 = E.scalar(w.subarray(0, 40));
  const w1 = E.scalar(w.subarray(40));
  w.fill(0);
  return { w0, w1 };
}

export async function derive(password, user, webId, salt, iterations, step) {
  const pw = input(password, user, webId);
  const prk = await pbkdf2Slices(pw, salt, iterations, step);
  pw.fill(0);
  const w = stretch(prk);
  prk.fill(0);
  return w;
}

export function verifier(w0, w1) {
  return concat(toBe(w0, 32), E.encode(E.mul(w1, E.G)));
}

export function share(w0, xIn) {
  let x = xIn;
  while (x === undefined || x === 0n)
    x = mod(E.scalar(random(48)), E.N);
  return { x, X: E.encode(E.add(E.mul(x, E.G), E.mul(w0, M))) };
}

export function transcript(context, idP, idV, X, Y, Z, V, w0) {
  return concat(field(utf8(context)), field(utf8(idP)), field(idV), field(E.encode(M)), field(E.encode(N)), field(X),
    field(Y), field(Z), field(V), field(toBe(w0, 32)));
}

export function finish(o) {
  const y = E.decode(o.Y);
  const t = E.add(y, E.neg(E.mul(o.w0, N)));
  if (t.z === 0n)
    throw new Error('spake2+ share is the identity');
  const Z = E.encode(E.mul(o.x, t));
  const V = E.encode(E.mul(o.w1, t));
  const tt = transcript(o.context || CONTEXT, o.idP, o.idV, o.X, o.Y, Z, V, o.w0);
  Z.fill(0);
  V.fill(0);
  const main = sha256(tt);
  tt.fill(0);
  const keys = hkdf(null, main, 'ConfirmationKeys', 64);
  const shared = hkdf(null, main, 'SharedKey', 32);
  main.fill(0);
  const confirmV = hmac(keys.subarray(32), o.X);
  const confirmP = hmac(keys.subarray(0, 32), o.Y);
  keys.fill(0);
  return { confirmP, confirmV, shared };
}
