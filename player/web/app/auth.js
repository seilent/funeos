import * as L from './link.js';
import * as store from './store.js';
import { sha256 } from './crypto/sha256.js';
import { Hmac, hmac, hkdf, expand } from './crypto/hmac.js';
import { x25519, BASE } from './crypto/x25519.js';
import * as spake from './crypto/spake2.js';
import { utf8, concat, le, random, same, wipe, marks } from './bytes.js';

export const ITERATIONS = 600000;

export function clean(s) {
  let out = '';
  let n = 0;
  for (const m of marks(s)) {
    if (m.hidden)
      continue;
    const b = utf8(m.text).length;
    if (n + b > L.C.webLabelMaxBytes)
      break;
    out += m.text;
    n += b;
  }
  return out;
}

export function fold(s) {
  return s.replace(/[A-Z]/g, (c) => c.toLowerCase());
}

export function checkUser(raw) {
  const user = raw.normalize('NFC');
  if (!user)
    return 'enter a username';
  if (utf8(user).length > L.C.webLabelMaxBytes)
    return 'the username is too long';
  if (clean(user) !== user)
    return 'the username has a character the device does not take';
  return '';
}

export function checkPassword(user, password, again) {
  const p = password.normalize('NFC');
  if ([...p].length < L.C.webPassMinChars)
    return 'the password needs at least ' + L.C.webPassMinChars + ' characters';
  if (utf8(p).length > L.C.webPassMaxBytes)
    return 'the password is too long';
  if (fold(p) === fold(user.normalize('NFC')))
    return 'the password cannot be the username';
  if (again !== undefined && again.normalize('NFC') !== p)
    return 'the passwords differ';
  return '';
}

export function label(ua) {
  const b = /Edg\//.test(ua) ? 'Edge' : /Firefox\//.test(ua) ? 'Firefox' : /Chrome\//.test(ua) ? 'Chrome' :
    /Safari\//.test(ua) ? 'Safari' : 'Browser';
  const o = /Android/.test(ua) ? 'Android' : /iPhone|iPad/.test(ua) ? 'iOS' : /Windows/.test(ua) ? 'Windows' :
    /Mac OS/.test(ua) ? 'macOS' : /Linux/.test(ua) ? 'Linux' : '';
  return clean(o ? b + ' on ' + o : b);
}

export function sealer(key) {
  const h = new Hmac(key);
  const padKey = h.mac(new Uint8Array(0), utf8('funeos-web pad key 1'), Uint8Array.of(1));
  let ctr = 0;
  return {
    wrap(frame) {
      if (ctr >= 0xffffffff)
        return null;
      ctr++;
      return { ctr, frame, mac: h.mac(le(ctr, 4), frame).slice(0, L.C.webMacBytes) };
    },
    peek() {
      return ctr + 1;
    },
    pad(dir, at, tag, data) {
      const info = concat(utf8('funeos-web scrob pad 1'), Uint8Array.of(dir), le(at, 4), Uint8Array.of(tag));
      const k = expand(padKey, info, data.length);
      const out = new Uint8Array(data.length);
      for (let i = 0; i < data.length; i++)
        out[i] = data[i] ^ k[i];
      k.fill(0);
      return out;
    },
    drop() {
      h.wipe();
      padKey.fill(0);
    },
  };
}

export function sas(pb, pd, nb, nd) {
  const h = sha256(utf8('funeos-web sas'), pb, pd, nb, nd);
  let v = 0n;
  for (let i = 0; i < 8; i++)
    v = v << 8n | BigInt(h[i]);
  const s = String(v % 1000000n).padStart(L.C.webSasDigits, '0');
  return s.slice(0, 3) + ' ' + s.slice(3);
}

export function pairKeys(sk, pb, pd, nb, nd) {
  const shared = x25519(sk, pd);
  const salt = concat(nb, nd);
  const token = hkdf(salt, shared, concat(utf8('funeos-web token 1'), pb, pd), 32);
  const key = hkdf(null, token, concat(utf8('funeos-web key 1'), nb, nd), 32);
  const pad = hkdf(salt, shared, concat(utf8('funeos-web account 1'), pb, pd), L.C.webScalarBytes + L.C.webShareBytes);
  wipe(shared);
  return { token, key, pad };
}

export function proof(t, nonce, boot) {
  return hmac(t, utf8('funeos-web auth 1'), nonce, le(boot, 8));
}

export function rotate(t, nonce) {
  return hkdf(null, t, concat(utf8('funeos-web rot 1'), nonce), 32);
}

export function sessionKey(t, nonce, boot) {
  return hkdf(null, t, concat(utf8('funeos-web key 1'), nonce, le(boot, 8)), 32);
}

const refused = (e) => e && e.code === L.E.refused;

export async function remembered(app, first) {
  let { s, hello } = first;
  let rec = store.read(hello.webId);
  if (!rec || !hello.bootId || !hello.webNonce)
    return null;
  const order = rec.next ? ['next', 'cur'] : ['cur'];
  for (let i = 0; i < order.length; i++) {
    if (i > 0) {
      s.close('proof by cur');
      ({ s, hello } = await app.session());
      rec = store.read(hello.webId);
      if (!rec)
        return null;
    }
    const t = order[i] === 'next' ? rec.next : rec.cur;
    if (!t)
      continue;
    let r;
    try {
      r = await s.request('WEB_AUTH', { tokenId: rec.tokenId, proof: proof(t, hello.webNonce, hello.bootId) },
        { plain: true });
    } catch (e) {
      if (refused(e))
        continue;
      s.close('auth ' + e.why);
      throw e;
    }
    const next = rotate(t, hello.webNonce);
    const kept = store.write(hello.webId, Object.assign({}, rec, { next })) &&
      same((store.read(hello.webId) || {}).next || new Uint8Array(0), next);
    if (!kept)
      store.drop(hello.webId);
    const key = sessionKey(next, hello.webNonce, hello.bootId);
    s.sealer = sealer(key);
    wipe(key);
    s.onSealed = () => {
      if (kept)
        store.write(hello.webId, Object.assign({}, rec, { cur: next, next: null }));
    };
    return { s, hello, name: r.name, user: rec.user, kept };
  }
  store.drop(hello.webId);
  s.close('token refused');
  return null;
}

export function firstPage(hello) {
  return !hello ? 'first' : hello.webAccount ? 'login' : hello.webUsbSetup ? 'usb' : 'first';
}

export async function pairBegin(app, usb = false) {
  const { s, hello } = await app.session();
  if (usb && !hello.webUsbSetup) {
    s.close('usb setup closed');
    return { gone: hello };
  }
  const sk = random(32);
  const pb = x25519(sk, BASE);
  const nb = random(L.C.webPairNonceBytes);
  let r;
  try {
    r = await s.request('WEB_PAIR_BEGIN', { commit: sha256(pb, nb) }, { plain: true });
  } catch (e) {
    wipe(sk);
    s.close('pair begin');
    if (e.code === L.E.busy && e.why === 'pairing')
      return { busy: true };
    if (e.code === L.E.busy && e.why === 'wait')
      return { slowed: true };
    if (refused(e))
      return { unarmed: true };
    throw e;
  }
  if (!r.key || r.key.length !== L.C.webKeyBytes || !r.nonce || r.nonce.length !== L.C.webPairNonceBytes) {
    wipe(sk);
    s.close('pair begin reply');
    throw new Error('pairing failed: pair again');
  }
  return { s, hello, sk, pb, nb, pd: r.key, nd: r.nonce, digits: sas(pb, r.key, nb, r.nonce) };
}

export async function pairEnd(p, name) {
  let k;
  try {
    k = pairKeys(p.sk, p.pb, p.pd, p.nb, p.nd);
  } catch (e) {
    p.s.close('pair keys');
    throw e;
  } finally {
    wipe(p.sk);
  }
  let r;
  try {
    r = await p.s.request('WEB_PAIR_END', { key: p.pb, nonce: p.nb, label: name }, { plain: true });
  } catch (e) {
    wipe(k.pad);
    wipe(k.key);
    wipe(k.token);
    p.s.close('pair end');
    if (refused(e))
      return { declined: true };
    throw e;
  }
  p.s.sealer = sealer(k.key);
  wipe(k.key);
  return Object.assign(p, { pad: k.pad, token: k.token, tokenId: r.tokenId, label: name });
}

export function pairLeave(p) {
  if (p.sk)
    wipe(p.sk);
  if (p.s)
    p.s.close('pairing left');
}

export function pairDrop(p) {
  p.dropped = true;
  wipe(p.pad);
  wipe(p.token);
  if (p.s)
    p.s.close('other digits');
}

function keep(webId, rec) {
  const ok = store.write(webId, rec) && same((store.read(webId) || {}).cur || new Uint8Array(0), rec.cur);
  if (!ok)
    store.drop(webId);
  return ok;
}

export async function account(p, raw, password, step, iterations = ITERATIONS) {
  const user = raw.normalize('NFC');
  const salt = random(L.C.webSaltBytes);
  const w = await spake.derive(password, fold(user), p.hello.webId, salt, iterations, step);
  if (p.dropped || p.s.closed)
    throw new Error('the pairing closed');
  const v = spake.verifier(w.w0, w.w1);
  for (let i = 0; i < v.length; i++)
    v[i] ^= p.pad[i];
  wipe(p.pad);
  const rec = { tokenId: p.tokenId, cur: p.token, next: null, label: p.label, user };
  const kept = keep(p.hello.webId, rec);
  let r;
  try {
    r = await p.s.request('WEB_ACCOUNT', { user, salt, iterations, verifier: v });
  } catch (e) {
    if (kept)
      store.drop(p.hello.webId);
    throw e;
  } finally {
    wipe(v);
    wipe(p.token);
  }
  return { s: p.s, hello: p.hello, name: r.name, user, kept, tokenId: r.tokenId };
}

export async function login(app, raw, password, remember, name, step) {
  const user = raw.normalize('NFC');
  const a = await app.session();
  let info;
  try {
    info = await a.s.request('WEB_LOGIN_INFO', { user }, { plain: true });
  } finally {
    a.s.close('login info');
  }
  if (!info.salt || info.salt.length !== L.C.webSaltBytes || !(info.iterations >= L.C.webIterationsMin) ||
    info.iterations > L.C.webIterationsMax)
    throw new Error('sign in failed: try again');
  const w = await spake.derive(password, fold(user), a.hello.webId, info.salt, info.iterations, step);
  const { s, hello } = await app.session();
  if (!hello.webId || !a.hello.webId || !same(hello.webId, a.hello.webId)) {
    s.close('another device');
    throw new Error('a different device answered at this address');
  }
  if (!hello.webNonce || !hello.bootId) {
    s.close('login hello');
    throw new Error('sign in failed: try again');
  }
  const x = spake.share(w.w0);
  let r;
  try {
    r = await s.request('WEB_LOGIN_BEGIN', { user, share: x.X }, { plain: true });
  } catch (e) {
    s.close('login begin');
    throw e;
  }
  let f;
  try {
    f = spake.finish({ w0: w.w0, w1: w.w1, x: x.x, X: x.X, Y: r.share, idP: fold(user), idV: hello.webId });
  } catch (e) {
    s.close('login share');
    throw e;
  }
  if (!r.confirm) {
    wipe(f.shared);
    s.close('login confirm');
    throw new Error('sign in failed: try again');
  }
  if (!same(f.confirmV, r.confirm)) {
    wipe(f.shared);
    s.close('login confirm');
    return { wrong: true };
  }
  let e;
  try {
    e = await s.request('WEB_LOGIN_END', { confirm: f.confirmP, remember, label: name }, { plain: true });
  } catch (err) {
    wipe(f.shared);
    s.close('login end');
    if (refused(err))
      return { wrong: true };
    throw err;
  }
  let kept = false;
  if (remember && e.tokenId) {
    const cur = hkdf(null, f.shared, 'funeos-web token 1', 32);
    kept = keep(hello.webId, { tokenId: e.tokenId, cur, next: null, label: name, user });
    wipe(cur);
  }
  const key = sessionKey(f.shared, hello.webNonce, hello.bootId);
  s.sealer = sealer(key);
  wipe(key);
  wipe(f.shared);
  return { s, hello, name: e.name, user, kept: kept || !remember };
}
