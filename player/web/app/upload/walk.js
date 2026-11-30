export const MAX = 10000;

function batch(reader) {
  return new Promise((resolve, reject) => reader.readEntries(resolve, reject));
}

function file(entry) {
  return new Promise((resolve, reject) => entry.file(resolve, reject));
}

export class TooMany extends Error {
  constructor(n) {
    super(n + ' entries, over ' + MAX);
    this.count = n;
  }
}

export async function walk(entries) {
  const out = { dirs: [], files: [] };
  let n = 0;
  const visit = async (e, base) => {
    const name = e.name.normalize('NFC');
    const path = base ? base + '/' + name : name;
    if (++n > MAX)
      throw new TooMany(n);
    if (e.isDirectory) {
      out.dirs.push(path);
      const r = e.createReader();
      for (;;) {
        const got = await batch(r);
        if (!got.length)
          break;
        for (const c of got)
          await visit(c, path);
      }
      return;
    }
    const f = await file(e);
    out.files.push({ path, size: f.size, mtime: f.lastModified, file: f });
  };
  for (const e of entries)
    if (e)
      await visit(e, '');
  return out;
}

export function picked(list) {
  const out = { dirs: [], files: [] };
  const seen = new Set();
  const files = [...list];
  if (files.length > MAX)
    throw new TooMany(files.length);
  for (const f of files) {
    const path = (f.webkitRelativePath || f.name).normalize('NFC');
    const parts = path.split('/');
    for (let i = 1; i < parts.length; i++) {
      const d = parts.slice(0, i).join('/');
      if (!seen.has(d)) {
        seen.add(d);
        out.dirs.push(d);
      }
    }
    out.files.push({ path, size: f.size, mtime: f.lastModified, file: f });
  }
  if (out.dirs.length + out.files.length > MAX)
    throw new TooMany(out.dirs.length + out.files.length);
  return out;
}

export function entries(dt) {
  const items = [...(dt.items || [])].filter((i) => i.kind === 'file');
  if (!items.length || typeof items[0].webkitGetAsEntry !== 'function')
    return null;
  return items.map((i) => i.webkitGetAsEntry());
}
