import * as L from './link.js';
import { Session } from './session.js';
import { Shell } from './ui/shell.js';
import { Transport } from './ui/transport.js';
import * as themes from './ui/themes.js';

const BACKOFF = String(L.C.backoffMs).split(',').map(Number);
const NOTE_MS = 10000;

export class App {
  constructor() {
    this.ears = new Map();
    this.session = null;
    this.hello = null;
    this.state = {};
    this.tries = 0;
    this.waiting = 0;
    this.shell = new Shell();
    this.transport = new Transport(this);
    document.addEventListener('visibilitychange', () => {
      if (!document.hidden && this.waiting === -1)
        this.connect();
    });
  }

  start() {
    themes.watch();
    this.connect();
  }

  on(name, fn) {
    if (!this.ears.has(name))
      this.ears.set(name, new Set());
    this.ears.get(name).add(fn);
    return () => this.ears.get(name).delete(fn);
  }

  emit(name, ...args) {
    for (const fn of this.ears.get(name) || [])
      fn(...args);
  }

  connect() {
    clearTimeout(this.waiting);
    this.waiting = 0;
    const s = new Session('ws://' + location.host + '/link', {
      push: (name, body, fields) => this.pushed(name, body, fields),
      close: (why) => this.closed(s, why),
    });
    this.session = s;
    s.start('web').then((hello) => this.opened(s, hello), () => {});
  }

  opened(s, hello) {
    if (s !== this.session)
      return;
    this.hello = hello;
    this.tries = 0;
    this.shell.say('link', '');
    this.emit('open', hello);
  }

  closed(s, why) {
    if (s !== this.session)
      return;
    this.hello = null;
    this.state = {};
    this.transport.update({});
    this.emit('close', why);
    this.shell.say('link', 'open WEB UI on the device');
    if (document.hidden) {
      this.waiting = -1;
      return;
    }
    const ms = BACKOFF[Math.min(this.tries, BACKOFF.length - 1)];
    this.tries++;
    this.waiting = setTimeout(() => this.connect(), ms);
  }

  pushed(name, body, fields) {
    if (name === 'STATE') {
      this.state = body;
      this.transport.update(body);
    }
    this.emit(name, body, fields);
  }

  request(name, body, opt) {
    if (!this.session)
      return Promise.reject(new Error('no link'));
    return this.session.request(name, body, opt);
  }

  push(name, body) {
    return this.session ? this.session.push(name, body) : false;
  }

  fail(what, e) {
    if (!this.main)
      return;
    this.shell.say('fail', what + ': ' + (e.why || e.message));
    clearTimeout(this.failT);
    this.failT = setTimeout(() => this.shell.say('fail', ''), NOTE_MS);
  }

  nowPlaying() {
    const c = this.shell.cur;
    if (this.shell.pages.has('nowplaying') && !(c && c.page === 'nowplaying'))
      this.shell.go('nowplaying');
  }
}
