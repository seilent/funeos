import * as L from '../link.js';
import * as auth from '../auth.js';
import { el, add, clear, icon } from './dom.js';

const GUARD_MS = 1000;

function button(text, fn) {
  const b = el('button', 'btn big f-b8 press', text);
  b.onclick = fn;
  return b;
}

function field(label, type, max) {
  const f = el('label', 'field');
  const input = el('input', 'edit');
  input.type = type;
  input.maxLength = max;
  input.autocomplete = type === 'password' ? 'current-password' : 'username';
  input.spellcheck = false;
  add(f, el('span', 'f-caps8', label), input);
  return { f, input };
}

function check(text, on) {
  const c = el('span', 'check f-sb10' + (on ? ' on' : ''));
  c.tabIndex = 0;
  c.setAttribute('role', 'checkbox');
  c.setAttribute('aria-checked', String(on));
  const box = el('span', 'box');
  box.appendChild(icon('check'));
  add(c, box, document.createTextNode(text));
  const flip = () => {
    const v = !c.classList.contains('on');
    c.classList.toggle('on', v);
    c.setAttribute('aria-checked', String(v));
  };
  c.onclick = flip;
  c.onkeydown = (e) => {
    if (e.key === ' ' || e.key === 'Enter') {
      e.preventDefault();
      flip();
    }
  };
  return c;
}

function why(e) {
  if (!e)
    return '';
  if (e.code === L.E.busy && e.why === 'wait')
    return 'too many tries: try again later';
  if (e.code === L.E.busy && e.why === 'full')
    return 'the device has no room for another browser';
  if (e.code === L.E.busy)
    return 'the device is busy: try again';
  return e.why || e.message || 'failed';
}

export class Login {
  constructor(app) {
    this.app = app;
    this.overlay = document.getElementById('overlay');
    this.on = false;
    this.pairing = null;
    this.run = 0;
    this.iterations = auth.ITERATIONS;
  }

  page(step) {
    clear(this.overlay);
    this.overlay.className = 'on wizard';
    this.on = true;
    const w = el('div', step ? 'wiz' : 'wiz bare');
    if (step)
      w.appendChild(el('div', 'step f-caps8', 'step ' + step + ' of 3'));
    this.overlay.appendChild(w);
    return w;
  }

  hide() {
    this.run++;
    if (!this.on)
      return;
    this.on = false;
    clear(this.overlay);
    this.overlay.className = '';
    this.drop();
  }

  drop() {
    if (this.pairing && !this.pairing.done)
      auth.pairDrop(this.pairing);
    this.pairing = null;
  }

  show(kind, note, info) {
    this.run++;
    this.drop();
    if (kind === 'tab')
      this.tab();
    else if (kind === 'first')
      this.arm(false, note);
    else if (kind === 'usb')
      this.account(false, null, note);
    else
      this.form(note, info);
  }

  tab() {
    const w = this.page(0);
    add(w, el('div', 'head f-caps30', 'open in another tab'),
      el('div', 'say f-z10', 'close the other tab to use WEB UI here'));
  }

  form(note, info) {
    const w = this.page(0);
    const user = field('username', 'text', L.C.webLabelMaxBytes);
    const pass = field('password', 'password', L.C.webPassMaxBytes);
    const keep = check('remember this browser', true);
    const err = el('div', 'err f-sb10', note || '');
    const go = button('sign in', () => this.signIn(user.input.value, pass.input, keep.classList.contains('on'), err, go));
    const reset = el('button', 'link', 'forgot the password? reset it with the device');
    reset.onclick = () => this.arm(true);
    pass.input.onkeydown = (e) => {
      if (e.key === 'Enter')
        go.click();
    };
    add(w, el('div', 'head f-caps30', 'sign in'), user.f, pass.f, keep, info && el('div', 'note f-z9', info), err,
      add(el('div', 'btns'), go), reset);
    user.input.focus();
  }

  async signIn(user, passInput, remember, err, go) {
    const password = passInput.value;
    if (!user || !password) {
      err.textContent = 'enter the username and the password';
      return;
    }
    go.disabled = true;
    err.textContent = 'signing in';
    try {
      const r = await auth.login(this.app, user, password, remember, this.app.name,
        (f) => { err.textContent = 'signing in ' + Math.round(f * 100) + ' %'; });
      if (r.wrong) {
        err.textContent = 'wrong username or password';
        passInput.value = '';
        go.disabled = false;
        return;
      }
      passInput.value = '';
      this.app.adopt(r);
    } catch (e) {
      passInput.value = '';
      err.textContent = why(e);
      go.disabled = false;
    }
  }

  arm(reset, note) {
    const w = this.page(1);
    const err = el('div', 'err f-sb10', note || '');
    const go = button('continue', () => this.begin(reset, err, go));
    const btns = add(el('div', 'btns'), go);
    if (reset)
      btns.appendChild(button('cancel', () => this.show('login')));
    add(w, el('div', 'head f-caps30', reset ? 'reset the password' : 'set up this browser'),
      el('div', 'say f-z10', 'on the device, open Settings > connect > WEB UI and press PAIR BROWSER'), err, btns);
    go.focus();
  }

  async begin(reset, err, go) {
    const run = this.run;
    go.disabled = true;
    err.textContent = '';
    let p;
    try {
      p = await auth.pairBegin(this.app);
    } catch (e) {
      err.textContent = why(e);
      go.disabled = false;
      return;
    }
    if (run !== this.run) {
      auth.pairLeave(p);
      return;
    }
    if (p.busy) {
      err.textContent = 'someone else is pairing: decline it on the device';
      go.disabled = false;
      return;
    }
    if (p.slowed) {
      err.textContent = 'too many tries: try again later';
      go.disabled = false;
      return;
    }
    if (p.unarmed) {
      err.textContent = 'the device is not waiting for a browser: ' +
        'open Settings > connect > WEB UI and press PAIR BROWSER, then continue';
      go.disabled = false;
      return;
    }
    this.pairing = p;
    const w = this.page(2);
    add(w, el('div', 'head f-caps30', reset ? 'reset the password' : 'set up this browser'),
      el('div', 'say f-z10', 'check the device shows'), el('div', 'digits f-light36', p.digits),
      el('div', 'say f-z10', 'and confirm on the device'));
    let r;
    try {
      r = await auth.pairEnd(p, this.app.name);
    } catch (e) {
      if (run === this.run && this.pairing === p) {
        this.pairing = null;
        this.arm(reset, why(e));
      }
      return;
    }
    if (run !== this.run || this.pairing !== p)
      return;
    if (r.declined) {
      this.pairing = null;
      this.arm(reset, 'the device did not confirm: pair again');
      return;
    }
    this.confirm(reset, r);
  }

  confirm(reset, p) {
    const w = this.page(2);
    const yes = button('the device showed ' + p.digits + ' and I confirmed', () => this.account(reset, p));
    const no = button('the device shows other digits or none', () => {
      auth.pairDrop(p);
      this.pairing = null;
      this.arm(reset);
    });
    for (const b of [yes, no]) {
      b.disabled = true;
      b.onkeydown = (e) => {
        if (e.key === 'Enter')
          e.preventDefault();
      };
    }
    const run = this.run;
    setTimeout(() => {
      if (run !== this.run || this.pairing !== p)
        return;
      yes.disabled = false;
      no.disabled = false;
    }, GUARD_MS);
    add(w, el('div', 'head f-caps30', reset ? 'reset the password' : 'set up this browser'),
      el('div', 'digits f-light36', p.digits), add(el('div', 'btns choices'), yes, no));
    if (document.activeElement && document.activeElement.blur)
      document.activeElement.blur();
  }

  account(reset, p, note) {
    const w = this.page(p ? 3 : 0);
    const user = field('username', 'text', L.C.webLabelMaxBytes);
    const pass = field('password', 'password', L.C.webPassMaxBytes);
    const again = field('confirm password', 'password', L.C.webPassMaxBytes);
    pass.input.autocomplete = 'new-password';
    again.input.autocomplete = 'new-password';
    const err = el('div', 'err f-sb10', note || '');
    const go = button('done', () => this.setup(reset, p, user.input.value, pass.input, again.input, err, go));
    add(w, el('div', 'head f-caps30', reset ? 'reset the password' : 'set up the account'), user.f, pass.f, again.f,
      el('div', 'note f-z9', 'use a password only for this device'), err, add(el('div', 'btns'), go));
    user.input.focus();
  }

  async setup(reset, p, user, passInput, againInput, err, go) {
    const run = this.run;
    const bad = auth.checkUser(user) || auth.checkPassword(user, passInput.value, againInput.value);
    if (bad) {
      err.textContent = bad;
      return;
    }
    if (p && p.s.closed) {
      auth.pairDrop(p);
      this.pairing = null;
      this.arm(reset, 'the pairing timed out: pair again');
      return;
    }
    go.disabled = true;
    const password = passInput.value;
    passInput.value = '';
    againInput.value = '';
    if (!p) {
      err.textContent = 'setting up';
      p = await this.usbPair(run);
      if (!p)
        return;
    }
    try {
      const r = await auth.account(p, user, password, (f) => {
        err.textContent = 'setting up ' + Math.round(f * 100) + ' %';
      }, this.iterations);
      p.done = true;
      r.hello.webAccount = true;
      r.hello.webUsbSetup = false;
      if (run === this.run)
        this.app.adopt(r);
      else
        r.s.close('pairing left');
    } catch (e) {
      auth.pairDrop(p);
      if (run === this.run && this.pairing === p) {
        this.pairing = null;
        if (p.usb)
          this.show(auth.firstPage(this.app.hello), 'the device did not take the account: try again');
        else
          this.arm(reset, 'the device did not take the account: pair again');
      }
    }
  }

  async usbPair(run) {
    let p;
    try {
      p = await auth.pairBegin(this.app, true);
    } catch (e) {
      if (run === this.run)
        this.show(auth.firstPage(this.app.hello), why(e));
      return null;
    }
    if (run !== this.run) {
      auth.pairLeave(p);
      return null;
    }
    if (p.gone) {
      this.show(auth.firstPage(p.gone), p.gone.webAccount ? 'an account is set up: sign in' : '');
      return null;
    }
    if (p.unarmed) {
      await this.freshPage(run);
      return null;
    }
    if (p.busy || p.slowed) {
      this.show('usb', p.busy ? 'the device is busy: try again' : 'too many tries: try again later');
      return null;
    }
    p.usb = true;
    this.pairing = p;
    let r;
    try {
      r = await auth.pairEnd(p, this.app.name);
    } catch (e) {
      if (run === this.run && this.pairing === p) {
        this.pairing = null;
        this.show(auth.firstPage(this.app.hello), why(e));
      }
      return null;
    }
    if (run !== this.run || this.pairing !== p)
      return null;
    if (r.declined) {
      this.pairing = null;
      await this.freshPage(run);
      return null;
    }
    return r;
  }

  async freshPage(run) {
    let hello = null, note = '';
    try {
      const f = await this.app.session();
      f.s.close('page pick');
      hello = f.hello;
    } catch (e) {
      note = why(e);
    }
    if (run !== this.run)
      return;
    this.show(auth.firstPage(hello || this.app.hello),
      note || (hello && hello.webAccount ? 'an account is set up: sign in' : ''));
  }
}
