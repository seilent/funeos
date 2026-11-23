export function mod(a, m) {
  const r = a % m;
  return r < 0n ? r + m : r;
}

export function pow(b, e, m) {
  let r = 1n;
  let x = mod(b, m);
  while (e > 0n) {
    if (e & 1n)
      r = r * x % m;
    x = x * x % m;
    e >>= 1n;
  }
  return r;
}

export function inv(a, m) {
  return pow(a, m - 2n, m);
}

export function fromBe(b) {
  let v = 0n;
  for (const x of b)
    v = v << 8n | BigInt(x);
  return v;
}

export function toBe(v, n) {
  const out = new Uint8Array(n);
  for (let i = n - 1; i >= 0; i--) {
    out[i] = Number(v & 0xffn);
    v >>= 8n;
  }
  return out;
}

export function fromLe(b) {
  let v = 0n;
  for (let i = b.length - 1; i >= 0; i--)
    v = v << 8n | BigInt(b[i]);
  return v;
}

export function toLe(v, n) {
  const out = new Uint8Array(n);
  for (let i = 0; i < n; i++) {
    out[i] = Number(v & 0xffn);
    v >>= 8n;
  }
  return out;
}
