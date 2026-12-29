import { fold, junk, pathWhy, image, join, split, bothName } from './names.js';

export function musicDir(root) {
  const hit = (root || []).find((e) => e.dir && fold(e.name) === 'music');
  return hit ? { name: hit.name, make: false } : { name: 'Music', make: true };
}

class Dir {
  constructor(rows) {
    this.rows = new Map();
    for (const r of rows || [])
      this.rows.set(fold(r.name), { name: r.name, dir: !!r.dir, size: Number(r.size || 0) });
    this.taken = new Map();
  }

  get(name) {
    return this.taken.get(fold(name)) || this.rows.get(fold(name));
  }

  has(name) {
    return !!this.get(name);
  }
}

export async function plan(drop, target, opt) {
  const vfat = opt.fs === 'vfat';
  const dirs = new Map();
  const open = async (path, fresh) => {
    if (!dirs.has(path))
      dirs.set(path, new Dir(fresh ? [] : await opt.list(path)));
    return dirs.get(path);
  };
  const resolve = async (rel) => {
    let cur = target;
    for (const c of rel ? rel.split('/') : []) {
      const r = (await open(cur)).get(c);
      cur = join(cur, r ? r.name : c);
    }
    return cur;
  };
  const out = { mkdir: [], files: [], skipped: [] };
  const refused = [];
  const under = (rel) => refused.some((r) => rel === r || rel.startsWith(r + '/'));
  for (const d of drop.dirs) {
    if (under(d))
      continue;
    const [up, name] = split(d);
    const why = junk(name) ? 'system folder' : pathWhy(join(target, d), vfat);
    if (why) {
      refused.push(d);
      out.skipped.push({ path: d, why, dir: true });
      continue;
    }
    const at = await resolve(up);
    const parent = await open(at);
    const there = parent.get(name);
    if (there && there.dir)
      continue;
    if (there) {
      refused.push(d);
      out.skipped.push({ path: d, why: 'a file of that name is there', dir: true });
      continue;
    }
    parent.taken.set(fold(name), { name, dir: true, made: true });
    await open(join(at, name), true);
    out.mkdir.push(join(at, name));
  }
  let all = null;
  for (const f of drop.files) {
    if (under(f.path)) {
      out.skipped.push({ path: f.path, why: 'in a skipped folder' });
      continue;
    }
    const [up, name] = split(f.path);
    if (junk(name)) {
      out.skipped.push({ path: f.path, why: 'system file' });
      continue;
    }
    const why = pathWhy(join(target, f.path), vfat, f.size);
    if (why) {
      out.skipped.push({ path: f.path, why });
      continue;
    }
    const at = await resolve(up);
    const d = await open(at);
    const there = d.get(name);
    if (there && there.dir) {
      out.skipped.push({ path: f.path, why: 'a folder of that name is there' });
      continue;
    }
    const mine = !!there && !!there.mine;
    if (there && !mine && there.size === f.size && !image(name)) {
      out.skipped.push({ path: f.path, why: 'already there' });
      continue;
    }
    let to = name;
    let keep = 0;
    let replace = false;
    if (there) {
      let act = all;
      if (!act) {
        const a = await opt.ask(f, join(at, name));
        act = a.act;
        if (a.all)
          all = act;
      }
      if (act === 'skip') {
        out.skipped.push({ path: f.path, why: '' });
        continue;
      }
      if (act === 'replace' && !mine) {
        replace = true;
        to = there.name;
      } else {
        let n = 2;
        while (d.has(bothName(name, n)))
          n++;
        to = bothName(name, n);
        keep = n;
        const long = pathWhy(join(at, to), vfat);
        if (long) {
          out.skipped.push({ path: f.path, why: long });
          continue;
        }
      }
    }
    d.taken.set(fold(to), { name: to, size: f.size, mine: true });
    if (to !== name && !d.taken.has(fold(name)))
      d.taken.set(fold(name), { name, size: f.size, mine: true });
    out.files.push({ path: f.path, to: join(at, to), name, keep, size: f.size, mtime: f.mtime, file: f.file, replace });
  }
  return out;
}
