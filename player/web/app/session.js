import * as L from './link.js';

const SLOW = new Set(['WEB_PAIR_BEGIN', 'WEB_PAIR_END', 'WEB_AUTH', 'WEB_ACCOUNT', 'WEB_LOGIN_BEGIN', 'WEB_LOGIN_END',
  'WEB_PLAY', 'CARD_OP', 'CARD_PLAN', 'CARD_PUT', 'CARD_MARK', 'CARD_END', 'CARD_LIST', 'STORAGE_GET', 'TRASH_LIST',
  'ART_GET', 'WEB_SCROB_LASTFM', 'WEB_SCROB_LB', 'LOGS_GET', 'CARD_GET', 'PHOTO_GET', 'TAG_GET', 'TAG_FIND',
  'TAG_SONGS', 'ADDR_OP']);
const MARGIN_MS = 2000;

export const APP_FEATURES = ['settings', 'eq', 'library', 'queue', 'art', 'lyrics', 'eqPresets', 'lyricsGet', 'stateClock',
  'eqSlots', 'eqGraphic', 'eqPass', 'outputKinds', 'rowConfirm', 'search', 'lyricsOffset', 'genres', 'queueAdd', 'eqStages',
  'liveRows', 'libSections', 'trackArtist', 'libNext', 'libDelete', 'quickplay', 'playlistEdit', 'trackInfo', 'artistSongs',
  'books', 'web', 'cardFiles', 'lyricsSyl', 'heartState'];

export const featureMask = (names) => names.reduce((m, n) => m | 1n << BigInt(L.F[n]), 0n);

export class LinkError extends Error {
  constructor(name, code, why, refused) {
    super(name + ': ' + (why || 'error ' + code));
    this.code = code;
    this.why = why || '';
    this.refused = refused || [];
  }
}

const WORDS = {
  [L.E.badValue]: 'refused', [L.E.busy]: 'busy', [L.E.refused]: 'refused', [L.E.tooBig]: 'too big',
  [L.E.staleRev]: 'library changed', [L.E.noLibrary]: 'no library', [L.E.noSpace]: 'full', [L.E.notFound]: 'not found',
  [L.E.readOnly]: 'read only', [L.E.exists]: 'already there', [L.E.cancelled]: 'cancelled', [L.E.noCard]: 'no card',
};

export function errWord(e) {
  return e.why || (e.code ? WORDS[e.code] || 'failed' : e.message);
}

export function deadlineMs(name) {
  if (name === 'LIB_DELETE')
    return L.C.libDeleteMs;
  return SLOW.has(name) ? L.C.svcReplyMs : L.C.requestTimeoutMs;
}

export class Session {
  constructor(url, hooks) {
    this.url = url;
    this.hooks = hooks;
    this.ws = null;
    this.reader = new L.Reader();
    this.seq = 0;
    this.open = new Map();
    this.hello = null;
    this.closed = false;
    this.why = '';
    this.sealer = null;
    this.sealed = new Set();
    this.onSealed = null;
    this.rx = Date.now();
    this.busyAt = 0;
    this.pinged = 0;
    this.timer = 0;
  }

  start(appVersion) {
    return new Promise((resolve, reject) => {
      this.ready = { resolve, reject };
      let ws;
      try {
        ws = new WebSocket(this.url, 'funeos-link.1');
      } catch (e) {
        this.close('socket ' + e.message);
        return;
      }
      ws.binaryType = 'arraybuffer';
      this.ws = ws;
      setTimeout(() => {
        if (!this.hello)
          this.close('no HELLO reply in ' + L.C.helloTimeoutMs + ' ms');
      }, L.C.helloTimeoutMs);
      ws.onopen = () => {
        this.rx = Date.now();
        this.raw('HELLO', L.WANT, this.next(), {
          magic: L.C.magic, major: L.C.major, minor: L.C.minor, appVersion,
          features: featureMask(APP_FEATURES),
        }, true);
        this.tick();
      };
      ws.onmessage = (ev) => this.read(new Uint8Array(ev.data));
      ws.onclose = (ev) => this.close(this.why || 'closed ' + ev.code);
      ws.onerror = () => this.close(this.why || 'socket error');
    });
  }

  next() {
    do
      this.seq = this.seq >= 0xffff ? 1 : this.seq + 1;
    while (this.open.has(this.seq));
    return this.seq;
  }

  raw(name, flags, seq, body, plain, pad) {
    const m = L.msg(name);
    const sealed = this.sealer && !plain && !(flags & L.REPLY);
    if (pad && pad.length) {
      if (!sealed)
        throw new LinkError(name, 0, 'not sealed');
      const at = this.sealer.peek();
      body = Object.assign({}, body);
      for (const k of pad)
        if (body[k] !== undefined)
          body[k] = this.sealer.pad(0, at, L.tagNum(name, k), body[k]);
    }
    const f = L.frame(m.id, flags, seq, L.encode(flags & L.REPLY ? name + '.reply' : name, body));
    if (sealed) {
      if (flags & L.WANT)
        this.sealed.add(seq);
      const w = this.sealer.wrap(f);
      if (!w) {
        this.close('seal counter at its end');
        return 0;
      }
      const s = L.msg('WEB_SEALED');
      this.ws.send(L.frame(s.id, 0, this.next(), L.encode('WEB_SEALED', w)));
      return w.ctr;
    }
    this.ws.send(f);
    return 0;
  }

  request(name, body = {}, opt = {}) {
    if (this.closed || !this.hello)
      return Promise.reject(new LinkError(name, 0, this.why || 'disconnected from the device'));
    const seq = this.next();
    return new Promise((resolve, reject) => {
      const ms = (opt.timeoutMs || deadlineMs(name)) + MARGIN_MS;
      const t = setTimeout(() => {
        this.open.delete(seq);
        this.sealed.delete(seq);
        reject(new LinkError(name, 0, 'no answer from the device'));
        this.tick();
      }, ms);
      const o = { name, resolve, reject, t, unpad: opt.unpad, ctr: 0 };
      this.open.set(seq, o);
      try {
        o.ctr = this.raw(name, L.WANT, seq, body, opt.plain, opt.pad);
      } catch (e) {
        clearTimeout(t);
        this.open.delete(seq);
        reject(e);
        return;
      }
      this.tick();
    });
  }

  push(name, body = {}, plain = false) {
    if (this.closed || !this.hello)
      return false;
    this.raw(name, 0, this.next(), body, plain);
    return true;
  }

  read(b) {
    this.rx = Date.now();
    this.pinged = 0;
    this.reader.feed(b);
    for (;;) {
      if (this.closed)
        return;
      const f = this.reader.next();
      if (this.reader.fault) {
        this.close('fault ' + this.reader.fault);
        return;
      }
      if (!f)
        break;
      let fields;
      try {
        fields = L.decodeFrame(f);
      } catch (e) {
        this.close(e.fault ? 'fault ' + e.fault : e.message);
        return;
      }
      this.frame(f, fields);
    }
    this.tick();
  }

  frame(f, fields) {
    const m = L.msg(f.type);
    const body = L.view(fields);
    if (f.flags & (L.REPLY | L.ERROR)) {
      if (m && m.name === 'HELLO' && !this.hello) {
        if (f.flags & L.ERROR) {
          this.close('hello refused ' + (body.text || body.code));
          return;
        }
        this.hello = body;
        this.ready.resolve(body);
        return;
      }
      const o = this.open.get(f.seq);
      if (!o || !m || o.name !== m.name)
        return;
      this.open.delete(f.seq);
      if (this.sealed.delete(f.seq) && this.onSealed) {
        const fn = this.onSealed;
        this.onSealed = null;
        fn();
      }
      clearTimeout(o.t);
      if (f.flags & L.ERROR) {
        o.reject(new LinkError(o.name, body.code, body.text, body.refused));
        return;
      }
      for (const k of (o.ctr && this.sealer && o.unpad) || [])
        if (body[k] instanceof Uint8Array)
          body[k] = this.sealer.pad(1, o.ctr, L.tagNum(o.name + '.reply', k), body[k]);
      o.resolve(body);
      return;
    }
    if (!this.hello) {
      if (m && m.name === 'BYE')
        this.close('bye ' + body.reason);
      return;
    }
    if (f.flags & L.WANT) {
      if (m && m.name === 'PING')
        this.raw('PING', L.REPLY, f.seq, {}, true);
      else
        this.ws.send(L.frame(f.type, L.REPLY | L.ERROR, f.seq, L.encode('error', { code: L.E.unknown, text: 'unknown' })));
      return;
    }
    if (!m)
      return;
    if (m.name === 'BYE') {
      this.close('bye ' + body.reason);
      return;
    }
    try {
      this.hooks.push(m.name, body, fields);
    } catch (e) {
      setTimeout(() => {
        throw e;
      });
    }
  }

  interval() {
    const h = this.hello || {};
    return this.open.size ? h.busyMs || L.C.keepaliveBusyMs : h.idleMs || L.C.keepaliveIdleMs;
  }

  tick() {
    clearTimeout(this.timer);
    if (this.closed)
      return;
    const now = Date.now();
    const iv = this.interval();
    const busy = this.open.size > 0;
    if (busy !== this.busyAt > 0) {
      this.busyAt = busy ? now : 0;
      this.pinged = 0;
      if (this.busyAt && this.hello && now - this.rx >= iv && (!document.hidden || this.hooks.playing()))
        this.raw('PING', L.WANT, this.next(), {}, true);
    }
    const quiet = now - Math.max(this.rx, this.busyAt);
    if (quiet >= L.C.deadIntervals * iv) {
      this.close('dead');
      return;
    }
    if (this.hello && quiet >= iv * (this.pinged + 1) && (!document.hidden || this.hooks.playing())) {
      this.pinged++;
      const seq = this.next();
      this.raw('PING', L.WANT, seq, {}, true);
    }
    this.timer = setTimeout(() => this.tick(), Math.max(50, Math.min(iv * (this.pinged + 1), L.C.deadIntervals * iv) - quiet));
  }

  close(why) {
    if (this.closed)
      return;
    this.closed = true;
    this.why = why;
    clearTimeout(this.timer);
    if (this.ws) {
      this.ws.onmessage = null;
      this.ws.onclose = null;
      this.ws.onerror = null;
      this.ws.close();
    }
    for (const o of this.open.values()) {
      clearTimeout(o.t);
      o.reject(new LinkError(o.name, 0, why));
    }
    this.open.clear();
    if (this.sealer)
      this.sealer.drop();
    this.reader = new L.Reader();
    if (this.ready && !this.hello)
      this.ready.reject(new LinkError('HELLO', 0, why));
    this.hooks.close(why);
  }
}
