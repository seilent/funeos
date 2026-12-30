import * as L from './link.js';
import { el, add } from './ui/dom.js';

const AGAIN_MS = 1000;
const SCHEME = 'http://';

export class Stations {
  constructor(app) {
    this.app = app;
    this.ears = new Set();
    this.gen = 0;
    this.reset();
    app.on('authed', () => this.load());
    app.on('ADDR_LIST', (b) => this.take(b));
    app.on('lost', () => this.moved(() => this.reset()));
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  moved(fn) {
    const was = { shown: this.shown };
    fn();
    for (const ear of this.ears)
      ear(was);
  }

  reset() {
    this.gen++;
    clearTimeout(this.timer);
    this.shown = false;
    this.rev = undefined;
    this.rows = [];
    this.playing = undefined;
    this.line = '';
    this.loading = false;
    this.again = false;
    this.got = [];
  }

  take(b) {
    if (b.kind !== 'station')
      return;
    if (b.offset !== undefined)
      this.got.push(b);
    this.moved(() => {
      this.shown = !!b.shown;
      this.playing = b.playing;
      this.line = b.line || '';
    });
    if (b.offset === undefined && b.rev !== this.rev)
      this.load();
  }

  async load() {
    if (this.loading) {
      this.again = true;
      return;
    }
    clearTimeout(this.timer);
    this.loading = true;
    this.again = false;
    const gen = this.gen;
    let late = false;
    try {
      await this.read(gen);
    } catch (e) {
      late = e.code === L.E.staleRev || e.code === L.E.busy;
      if (gen === this.gen && !late && e.code !== L.E.off)
        this.app.fail('radio', e);
    }
    if (gen !== this.gen)
      return;
    this.loading = false;
    if (late)
      this.timer = setTimeout(() => this.load(), AGAIN_MS);
    else if (this.again)
      this.load();
  }

  async read(gen) {
    const rows = [];
    let at = 0;
    let rev;
    for (;;) {
      this.got = [];
      const r = await this.send('page', at ? { offset: at, rev } : {});
      if (gen !== this.gen)
        return;
      for (const b of this.got)
        rows.push(...(b.row || []));
      rev = r.rev;
      if (!r.next || r.next <= at)
        break;
      at = r.next;
    }
    this.moved(() => {
      this.rows = rows;
      this.rev = rev;
    });
  }

  send(cmd, body) {
    return this.app.request('ADDR_OP', Object.assign({ cmd, kind: 'station' }, body));
  }

  play(r) {
    return this.send('play', { id: r.id }).catch((e) => this.app.fail('play', e));
  }

  add() {
    this.form('add station', { name: '', address: SCHEME }, (v) => this.send('add', v));
  }

  change(r) {
    this.form('edit station', r, (v) => this.send('change', Object.assign({ id: r.id }, v)));
  }

  remove(r) {
    this.app.shell.dialog((box, close) => {
      box.classList.add('msg');
      const name = el('div', 'txt f-sb10', r.name);
      name.dir = 'auto';
      const err = el('div', 'err f-sb10');
      const yes = el('button', 'btn big f-b8 press hov', 'yes');
      const no = el('button', 'btn big f-b8 press hov', 'no');
      yes.onclick = async () => {
        yes.disabled = true;
        try {
          await this.send('remove', { id: r.id });
          close();
        } catch (e) {
          err.textContent = this.app.why(e);
          yes.disabled = false;
        }
      };
      no.onclick = close;
      add(box, el('div', 'head f-uc21', 'delete station?'), name, err, add(el('div', 'btns'), yes, no));
      no.focus();
    });
  }

  form(head, r, fn) {
    this.app.shell.dialog((box, close) => {
      box.classList.add('zf');
      const field = (label, value) => {
        const input = el('input', 'edit');
        input.value = value;
        box.appendChild(add(el('label', 'tag'), el('span', 'f-caps8', label), input));
        return input;
      };
      box.appendChild(el('div', 'head f-uc21', head));
      const name = field('name', r.name);
      const address = field('address', r.address);
      address.inputMode = 'url';
      address.dir = 'ltr';
      name.dir = 'auto';
      const err = el('div', 'err f-sb10');
      const ok = el('button', 'btn big f-b8 press', 'ok');
      const no = el('button', 'btn big f-b8 press', 'cancel');
      ok.onclick = async () => {
        const v = { name: name.value.trim(), address: address.value.trim().replace(/^http:\/\/(?=https?:\/\/)/i, '') };
        if (ok.disabled || !v.address || v.address === SCHEME)
          return;
        ok.disabled = true;
        try {
          await fn(v);
          close();
        } catch (e) {
          err.textContent = this.app.why(e);
        }
        ok.disabled = false;
      };
      no.onclick = close;
      for (const input of [name, address])
        input.onkeydown = (e) => {
          if (e.key === 'Enter')
            ok.click();
        };
      add(box, err, add(el('div', 'btns'), ok, no));
      address.setSelectionRange(address.value.length, address.value.length);
      (r.id === undefined ? address : name).focus();
    });
  }
}
