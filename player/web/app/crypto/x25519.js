import { mod, inv, fromLe, toLe } from './bigint.js';

const P = (1n << 255n) - 19n;
const A24 = 121665n;
export const BASE = toLe(9n, 32);

export function x25519(scalar, u) {
  const k = Uint8Array.from(scalar);
  k[0] &= 248;
  k[31] &= 127;
  k[31] |= 64;
  const n = fromLe(k);
  k.fill(0);
  const x1 = fromLe(u) & ((1n << 255n) - 1n);
  let x2 = 1n;
  let z2 = 0n;
  let x3 = x1;
  let z3 = 1n;
  let swap = 0n;
  for (let t = 254n; t >= 0n; t--) {
    const kt = n >> t & 1n;
    swap ^= kt;
    if (swap) {
      [x2, x3] = [x3, x2];
      [z2, z3] = [z3, z2];
    }
    swap = kt;
    const a = mod(x2 + z2, P);
    const aa = a * a % P;
    const b = mod(x2 - z2, P);
    const bb = b * b % P;
    const e = mod(aa - bb, P);
    const c = mod(x3 + z3, P);
    const d = mod(x3 - z3, P);
    const da = d * a % P;
    const cb = c * b % P;
    x3 = mod((da + cb) * (da + cb), P);
    z3 = mod(x1 * mod((da - cb) * (da - cb), P), P);
    x2 = aa * bb % P;
    z2 = mod(e * mod(aa + A24 * e, P), P);
  }
  if (swap) {
    [x2, x3] = [x3, x2];
    [z2, z3] = [z3, z2];
  }
  const out = toLe(mod(x2 * inv(z2, P), P), 32);
  if (out.every((v) => v === 0))
    throw new Error('x25519 gives zero');
  return out;
}
