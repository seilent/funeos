export function utf8(s) {
  const out = [];
  for (let i = 0; i < s.length; i++) {
    let c = s.charCodeAt(i);
    if (c >= 0xd800 && c < 0xdc00 && i + 1 < s.length) {
      const d = s.charCodeAt(i + 1);
      if (d >= 0xdc00 && d < 0xe000) {
        c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
        i++;
      }
    }
    if (c >= 0xd800 && c < 0xe000)
      c = 0xfffd;
    if (c < 0x80)
      out.push(c);
    else if (c < 0x800)
      out.push(0xc0 | c >> 6, 0x80 | c & 63);
    else if (c < 0x10000)
      out.push(0xe0 | c >> 12, 0x80 | c >> 6 & 63, 0x80 | c & 63);
    else
      out.push(0xf0 | c >> 18, 0x80 | c >> 12 & 63, 0x80 | c >> 6 & 63, 0x80 | c & 63);
  }
  return Uint8Array.from(out);
}

function hiddenMark(c) {
  return c < 0x20 || c === 0x7f || (c >= 0x80 && c < 0xa0) || c === 0xad || c === 0x61c || c === 0x180e ||
    c === 0x200b || c === 0x200e || c === 0x200f || (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x2069) ||
    c === 0xfeff || (c >= 0xfff9 && c <= 0xfffb) || (c >= 0xe0000 && c <= 0xe007f);
}

export function marks(s) {
  const cps = Array.from(s);
  const out = [];
  for (let i = 0; i < cps.length; i++) {
    const c = cps[i].codePointAt(0);
    if (c === 0x1f3f4) {
      let j = i + 1;
      while (j < cps.length && cps[j].codePointAt(0) >= 0xe0020 && cps[j].codePointAt(0) <= 0xe007e)
        j++;
      if (j > i + 1 && j < cps.length && cps[j].codePointAt(0) === 0xe007f) {
        out.push({ text: cps.slice(i, j + 1).join(''), hidden: false });
        i = j;
        continue;
      }
    }
    out.push({ text: cps[i], hidden: hiddenMark(c) });
  }
  return out;
}

export function text(b) {
  let s = '';
  for (let i = 0; i < b.length;) {
    const c = b[i];
    let n = 0;
    let v = 0;
    let min = 0;
    if (c < 0x80) {
      s += String.fromCharCode(c);
      i++;
      continue;
    }
    if (c >= 0xc2 && c < 0xe0) {
      n = 1;
      v = c & 31;
      min = 0x80;
    } else if (c >= 0xe0 && c < 0xf0) {
      n = 2;
      v = c & 15;
      min = 0x800;
    } else if (c >= 0xf0 && c < 0xf5) {
      n = 3;
      v = c & 7;
      min = 0x10000;
    }
    let k = 0;
    while (n && k < n && i + 1 + k < b.length && (b[i + 1 + k] & 0xc0) === 0x80) {
      v = v << 6 | b[i + 1 + k] & 63;
      k++;
    }
    if (!n || k < n || v < min || v > 0x10ffff || (v >= 0xd800 && v < 0xe000)) {
      s += '\ufffd';
      i += Math.max(1, k + (n ? 1 : 0));
      continue;
    }
    s += String.fromCodePoint(v);
    i += n + 1;
  }
  return s;
}

export function hex(b) {
  let s = '';
  for (const v of b)
    s += (v < 16 ? '0' : '') + v.toString(16);
  return s;
}

export function unhex(s) {
  const out = new Uint8Array(s.length >> 1);
  for (let i = 0; i < out.length; i++)
    out[i] = parseInt(s.substr(i * 2, 2), 16);
  return out;
}

export function concat(...parts) {
  let n = 0;
  for (const p of parts)
    n += p.length;
  const out = new Uint8Array(n);
  let at = 0;
  for (const p of parts) {
    out.set(p, at);
    at += p.length;
  }
  return out;
}

export function same(a, b) {
  if (a.length !== b.length)
    return false;
  let d = 0;
  for (let i = 0; i < a.length; i++)
    d |= a[i] ^ b[i];
  return d === 0;
}

export function le(v, n) {
  const out = new Uint8Array(n);
  let x = BigInt(v);
  for (let i = 0; i < n; i++) {
    out[i] = Number(x & 0xffn);
    x >>= 8n;
  }
  return out;
}

export function random(n) {
  const out = new Uint8Array(n);
  crypto.getRandomValues(out);
  return out;
}

export function wipe(b) {
  if (b)
    b.fill(0);
}
