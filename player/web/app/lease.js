import { hex, random } from './bytes.js';

export const KEY = 'funeos-web/lease';
export const RENEW_MS = 5000;
export const STALE_MS = 15000;
export const CHECK_MS = 100;

const attempt = (fn) => {
  try {
    fn();
    return true;
  } catch (e) {
    return false;
  }
};

export class Lease {
  constructor(env) {
    this.env = env;
    this.tab = hex(random(8));
    this.held = false;
    this.timer = 0;
    this.lost = null;
  }

  read() {
    try {
      const v = JSON.parse(this.env.store.getItem(KEY) || 'null');
      return v && typeof v.tab === 'string' && typeof v.at === 'number' ? v : null;
    } catch (e) {
      return null;
    }
  }

  write() {
    return attempt(() => this.env.store.setItem(KEY, JSON.stringify({ tab: this.tab, at: this.env.now() })));
  }

  free() {
    const v = this.read();
    return !v || v.tab === this.tab || this.env.now() - v.at >= STALE_MS;
  }

  acquire() {
    return new Promise((resolve) => {
      if (!this.free()) {
        resolve(false);
        return;
      }
      if (!this.write()) {
        resolve(this.keep());
        return;
      }
      this.env.later(() => {
        const v = this.read();
        resolve(v && v.tab === this.tab ? this.keep() : false);
      }, CHECK_MS);
    });
  }

  keep() {
    this.held = true;
    this.env.stop(this.timer);
    const renew = () => {
      const v = this.read();
      if (v && v.tab !== this.tab) {
        this.drop();
        return;
      }
      this.write();
      this.timer = this.env.later(renew, RENEW_MS);
    };
    this.timer = this.env.later(renew, RENEW_MS);
    return true;
  }

  drop() {
    if (!this.held)
      return;
    this.held = false;
    this.env.stop(this.timer);
    if (this.lost)
      this.lost();
  }

  changed(key, value) {
    if (key !== KEY || !this.held)
      return;
    let v = null;
    try {
      v = JSON.parse(value || 'null');
    } catch (e) {
      v = null;
    }
    if (v && v.tab !== this.tab)
      this.drop();
  }

  release() {
    this.env.stop(this.timer);
    const v = this.read();
    const mine = this.held && v && v.tab === this.tab;
    this.held = false;
    if (mine)
      attempt(() => this.env.store.removeItem(KEY));
  }
}
