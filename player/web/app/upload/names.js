import { marks } from '../bytes.js';

export const DEPTH = 64;
export const UNITS = 255;
export const VFAT_MAX = 4294967295;
export const AREA = ':internal';
export const ROOTS = ['card', 'internal storage'];

const ROOT_LOCKS = ['playlists', 'eq', 'backup', 'funeos-backup', 'funeos-logs', 'funeos-player', 'wifi.txt'];
const ROOT_TAILS = ['.upt', '.sig', '.k', '.push', '.fnpl'];
const ROOT_HEADS = ['v1.upt.', 'r1.upt.', 'ap80.upt.', 'update.upt.'];
const UPDATES = { a105: 'a105.upt', a30: 'a30.upg', a40: 'a40.upg', a50: 'a50.upg', m500: 'm500.upt' };
const JUNK = ['.ds_store', 'thumbs.db', 'desktop.ini'];
const BAD = '"*:<>?\\|/';

export function internal(path) {
  return path === AREA || path.startsWith(AREA + '/');
}

export function rel(path) {
  return internal(path) ? path.slice(AREA.length + 1) : path;
}

export function root(area) {
  return area ? AREA : '';
}

export function fold(s) {
  return s.normalize('NFC').toLowerCase();
}

export function junk(name) {
  return JUNK.includes(fold(name)) || name.startsWith('._');
}

export function aliasShape(name) {
  const dot = name.lastIndexOf('.');
  const base = dot < 0 ? name : name.slice(0, dot);
  const ext = dot < 0 ? 0 : name.length - dot - 1;
  if (!base || base.length > 8 || ext > 3)
    return false;
  const t = base.lastIndexOf('~');
  return t >= 0 && t + 1 < base.length && /^[0-9]+$/.test(base.slice(t + 1));
}

export function nameWhy(name, vfat) {
  if (!name || name === '.' || name === '..')
    return 'empty name';
  if (name.length > UNITS)
    return 'name over ' + UNITS + ' characters';
  for (const m of marks(name)) {
    const c = m.text.codePointAt(0);
    if (m.hidden || BAD.includes(m.text) || (c >= 0xd800 && c < 0xe000))
      return 'a character the card does not take';
  }
  if (name.endsWith('.') || name.endsWith(' '))
    return 'ends with a dot or a space';
  if (vfat && aliasShape(name))
    return 'a name like ABCDEF~1';
  return '';
}

export function image(name) {
  return /\.(upt|upg)(\.sig)?$/.test(fold(name));
}

let update = '';

export function setBoard(board) {
  update = UPDATES[board] || '';
}

export function locked(parts, card) {
  if (parts.some((p) => p.startsWith('.')))
    return true;
  if (!parts.length)
    return false;
  const top = fold(parts[0]);
  if (card && parts.length === 1 && update && (top === update || top === update + '.sig'))
    return false;
  return ROOT_LOCKS.includes(top) || ROOT_TAILS.some((t) => top.endsWith(t)) || top.includes('.part.') ||
    ROOT_HEADS.some((h) => top.startsWith(h));
}

export function depthWhy(path) {
  return rel(path).split('/').length > DEPTH ? 'deeper than ' + DEPTH + ' folders' : '';
}

export function pathWhy(path, vfat, size) {
  const parts = rel(path).split('/');
  const deep = depthWhy(path);
  if (deep)
    return deep;
  for (const p of parts) {
    const w = nameWhy(p, vfat);
    if (w)
      return w;
  }
  if (locked(parts, !internal(path)))
    return 'a name the device keeps for itself';
  if (vfat && size !== undefined && size > VFAT_MAX)
    return 'over 4 GB on a FAT32 card';
  return '';
}

export function join(...parts) {
  return parts.filter(Boolean).join('/');
}

export function split(path) {
  const at = path.lastIndexOf('/');
  return at < 0 ? ['', path] : [path.slice(0, at), path.slice(at + 1)];
}

export function bothName(name, n) {
  const dot = name.lastIndexOf('.');
  if (dot <= 0)
    return name + ' (' + n + ')';
  return name.slice(0, dot) + ' (' + n + ')' + name.slice(dot);
}
