import { mod, pow, inv, fromBe, toBe } from './bigint.js';

export const P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffffn;
export const N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551n;
const B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604bn;
export const G = {
  x: 0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296n,
  y: 0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5n,
  z: 1n,
};
export const ZERO = { x: 0n, y: 1n, z: 0n };

const rhs = (x) => mod(x * x * x - 3n * x + B, P);

export function onCurve(x, y) {
  return x < P && y < P && mod(y * y, P) === rhs(x);
}

export function dbl(p) {
  if (p.z === 0n || p.y === 0n)
    return ZERO;
  const delta = p.z * p.z % P;
  const gamma = p.y * p.y % P;
  const beta = p.x * gamma % P;
  const alpha = 3n * mod(p.x - delta, P) * (p.x + delta) % P;
  const x = mod(alpha * alpha - 8n * beta, P);
  const z = mod((p.y + p.z) * (p.y + p.z) - gamma - delta, P);
  const y = mod(alpha * (4n * beta - x) - 8n * gamma * gamma, P);
  return { x, y, z };
}

export function add(p, q) {
  if (p.z === 0n)
    return q;
  if (q.z === 0n)
    return p;
  const z1z1 = p.z * p.z % P;
  const z2z2 = q.z * q.z % P;
  const u1 = p.x * z2z2 % P;
  const u2 = q.x * z1z1 % P;
  const s1 = p.y * q.z % P * z2z2 % P;
  const s2 = q.y * p.z % P * z1z1 % P;
  const h = mod(u2 - u1, P);
  const r = mod(2n * (s2 - s1), P);
  if (h === 0n)
    return r === 0n ? dbl(p) : ZERO;
  const i = 4n * h * h % P;
  const j = h * i % P;
  const v = u1 * i % P;
  const x = mod(r * r - j - 2n * v, P);
  const y = mod(r * (v - x) - 2n * s1 * j, P);
  const z = mod(((p.z + q.z) * (p.z + q.z) - z1z1 - z2z2) * h, P);
  return { x, y, z };
}

export function neg(p) {
  return { x: p.x, y: mod(-p.y, P), z: p.z };
}

export function mul(k, p) {
  let r = ZERO;
  const n = mod(k, N);
  for (let i = BigInt(n.toString(2).length) - 1n; i >= 0n; i--) {
    r = dbl(r);
    if (n >> i & 1n)
      r = add(r, p);
  }
  return r;
}

export function affine(p) {
  if (p.z === 0n)
    return null;
  const zi = inv(p.z, P);
  const zi2 = zi * zi % P;
  return { x: p.x * zi2 % P, y: p.y * zi2 % P * zi % P };
}

export function encode(p) {
  const a = affine(p);
  if (!a)
    throw new Error('p256 identity has no encoding');
  const out = new Uint8Array(65);
  out[0] = 4;
  out.set(toBe(a.x, 32), 1);
  out.set(toBe(a.y, 32), 33);
  return out;
}

export function decode(b) {
  if (b.length === 65 && b[0] === 4) {
    const x = fromBe(b.subarray(1, 33));
    const y = fromBe(b.subarray(33));
    if (!onCurve(x, y))
      throw new Error('p256 point off the curve');
    return { x, y, z: 1n };
  }
  if (b.length === 33 && (b[0] === 2 || b[0] === 3)) {
    const x = fromBe(b.subarray(1));
    if (x >= P)
      throw new Error('p256 point off the curve');
    let y = pow(rhs(x), (P + 1n) / 4n, P);
    if (mod(y * y, P) !== rhs(x))
      throw new Error('p256 point off the curve');
    if (Number(y & 1n) !== (b[0] & 1))
      y = P - y;
    return { x, y, z: 1n };
  }
  throw new Error('p256 point of ' + b.length + ' bytes');
}

export function scalar(b) {
  return mod(fromBe(b), N);
}
