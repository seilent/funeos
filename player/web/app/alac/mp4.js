import { cookie, packetMax } from './alac.js';

const HEAD = 65536;
const TRAK_MAX = 16 << 20;
const TOP_BOXES = 1000;

const u32 = (b, i) => (b[i] << 24 | b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3]) >>> 0;
const u64 = (b, i) => u32(b, i) * 4294967296 + u32(b, i + 4);
const i32 = (b, i) => u32(b, i) | 0;
const i64 = (b, i) => i32(b, i) * 4294967296 + u32(b, i + 4);
const fourcc = (b, i) => String.fromCharCode(b[i], b[i + 1], b[i + 2], b[i + 3]);

function bad(why) {
  throw new Error(why);
}

function header(b, i, room) {
  if (room < 8 || b.length - i < 8)
    return null;
  let size = u32(b, i);
  let head = 8;
  if (size === 1) {
    if (room < 16 || b.length - i < 16)
      return null;
    size = u64(b, i + 8);
    head = 16;
  } else if (size === 0) {
    size = room;
  }
  return size < head || size > room ? null : { type: fourcc(b, i + 4), head, size };
}

function* boxes(b) {
  for (let at = 0; at < b.length;) {
    const h = header(b, at, b.length - at);
    if (!h)
      return;
    yield { type: h.type, body: b.subarray(at + h.head, at + h.size), all: b.subarray(at, at + h.size) };
    at += h.size;
  }
}

function find(b, type) {
  for (const x of boxes(b))
    if (x.type === type)
      return x.body;
  return null;
}

function table(b, head, each) {
  if (!b || b.length < head)
    return null;
  const count = Math.min(u32(b, head - 4), Math.floor((b.length - head) / each));
  return { b: b.subarray(head, head + count * each), count };
}

function entryCookie(b) {
  for (const x of boxes(b)) {
    if (x.type === 'alac')
      return cookie(x.all);
    if (x.type === 'wave')
      return entryCookie(x.body);
  }
  return null;
}

function soundEntry(stsd) {
  for (const x of boxes(stsd.subarray(8))) {
    if (x.type !== 'alac' || x.body.length < 28)
      continue;
    const version = x.body[8] << 8 | x.body[9];
    return entryCookie(x.body.subarray(28 + (version === 1 ? 16 : version === 2 ? 36 : 0)));
  }
  return null;
}

function edit(b) {
  if (!b || b.length < 8)
    return null;
  const wide = b[0] === 1;
  const each = wide ? 20 : 12;
  for (let i = 0, at = 8; i < u32(b, 4) && at + each <= b.length; i++, at += each) {
    const start = wide ? i64(b, at + 8) : i32(b, at + 4);
    if (start >= 0)
      return { start, length: wide ? u64(b, at) : u32(b, at) };
  }
  return null;
}

function gapless(udta) {
  const meta = find(udta, 'meta');
  const ilst = meta && find(fourcc(meta, 4) === 'hdlr' ? meta : meta.subarray(4), 'ilst');
  if (!ilst)
    return null;
  for (const x of boxes(ilst)) {
    if (x.type !== '----')
      continue;
    const name = find(x.body, 'name');
    const data = find(x.body, 'data');
    if (!name || !data || String.fromCharCode(...name.subarray(4, 20)) !== 'iTunSMPB')
      continue;
    const f = String.fromCharCode(...data.subarray(8, 128)).trim().split(/\s+/).map((v) => parseInt(v, 16));
    if (f.length > 3 && f.slice(0, 4).every((v) => v >= 0))
      return { start: f[1], length: f[3] };
  }
  return null;
}

class Track {
  constructor(t) {
    Object.assign(this, t);
    this.runs = [];
    let packets = 0;
    let time = 0;
    for (let i = 0; i < this.stts.count; i++) {
      const count = Math.min(u32(this.stts.b, i * 8), this.stsz.count - packets);
      const each = u32(this.stts.b, i * 8 + 4);
      if (!count)
        continue;
      this.runs.push({ packets, time, count, each });
      packets += count;
      time += count * each;
    }
    this.packets = packets;
    this.total = time;
    this.chunks = [];
    let first = 0;
    for (let i = 0; i < this.stsc.count && first < packets; i++) {
      const chunk = Math.max(u32(this.stsc.b, i * 12), 1) - 1;
      const each = u32(this.stsc.b, i * 12 + 4);
      const next = i + 1 < this.stsc.count ? u32(this.stsc.b, i * 12 + 12) - 1 : this.stco.count;
      if (next <= chunk || !each)
        bad('chunk table');
      this.chunks.push({ first, chunk, each });
      first += (next - chunk) * each;
    }
    if (!packets || first < packets)
      bad('sample tables');
  }

  size(i) {
    return this.stsz.fixed || u32(this.stsz.b, i * 4);
  }

  at(i) {
    const run = this.chunks.findLast((c) => c.first <= i);
    const n = Math.floor((i - run.first) / run.each);
    const chunk = run.chunk + n;
    if (chunk >= this.stco.count)
      bad('chunk offset');
    let off = this.stco.wide ? u64(this.stco.b, chunk * 8) : u32(this.stco.b, chunk * 4);
    const start = run.first + n * run.each;
    if (this.stsz.fixed)
      off += (i - start) * this.stsz.fixed;
    else
      for (let k = start; k < i; k++)
        off += this.size(k);
    return { off, last: start + run.each };
  }

  * from(i) {
    while (i < this.packets) {
      let { off, last } = this.at(i);
      for (last = Math.min(last, this.packets); i < last; i++) {
        const size = this.size(i);
        if (!size || size > this.packetMax || off + size > this.fileSize)
          bad(`packet ${i} is empty, too large or outside the file`);
        yield { i, off, size };
        off += size;
      }
    }
  }

  packetAt(time) {
    const run = this.runs.findLast((r) => r.time <= time) || this.runs[0];
    const n = run.each ? Math.min(Math.floor((time - run.time) / run.each), run.count - 1) : 0;
    return { i: run.packets + n, time: run.time + n * run.each };
  }
}

function sound(trak, movieScale, fileSize) {
  const mdia = find(trak, 'mdia');
  const hdlr = mdia && find(mdia, 'hdlr');
  if (!hdlr || hdlr.length < 12 || fourcc(hdlr, 8) !== 'soun')
    return null;
  const mdhd = find(mdia, 'mdhd');
  const minf = find(mdia, 'minf');
  const stbl = minf && find(minf, 'stbl');
  const stsd = stbl && find(stbl, 'stsd');
  if (!stsd || !mdhd || mdhd.length < 24)
    bad('sound track');
  const config = soundEntry(stsd);
  if (!config)
    bad('not alac, or its setup is not known');
  const stszBody = find(stbl, 'stsz');
  const fixed = stszBody && stszBody.length >= 12 ? u32(stszBody, 4) : 0;
  const stsz = fixed ? { fixed, count: Math.min(u32(stszBody, 8), Math.floor(fileSize / fixed)) } :
    table(stszBody, 12, 4);
  const near = find(stbl, 'stco');
  const stco = near ? table(near, 8, 4) : table(find(stbl, 'co64'), 8, 8);
  const stts = table(find(stbl, 'stts'), 8, 8);
  const stsc = table(find(stbl, 'stsc'), 8, 12);
  if (!stsz || !stco || !stts || !stsc)
    bad('sample tables');
  stco.wide = !near;
  const scale = u32(mdhd, mdhd[0] === 1 ? 20 : 12);
  if (!scale)
    bad('time scale');
  const edts = find(trak, 'edts');
  const t = new Track({ config, scale, fileSize, packetMax: packetMax(config), stsz, stco, stts, stsc });
  t.edit = edit(edts && find(edts, 'elst'));
  if (t.edit && t.edit.length)
    t.edit.length = movieScale ? Math.round(t.edit.length * scale / movieScale) : 0;
  return t;
}

function trim(t, tag) {
  const e = t.edit && (t.edit.start > 0 || !tag) ? t.edit : null;
  const start = Math.min(e ? e.start : tag ? tag.start : 0, t.total);
  const length = e ? e.length || t.total - start : tag ? tag.length : t.total;
  t.start = start;
  t.length = Math.min(length, t.total - start);
}

export async function open(read, fileSize) {
  let held = { off: 0, b: await read(0, Math.min(HEAD, fileSize)) };
  const has = (off, n) => off >= held.off && off + n <= held.off + held.b.length;
  const get = async (off, n) => {
    if (!has(off, n))
      held = { off, b: await read(off, Math.min(Math.max(n, HEAD), fileSize - off)) };
    if (!has(off, n))
      bad('file ends early');
    return held.b.subarray(off - held.off, off - held.off + n);
  };
  const headAt = async (off, end) => header(await get(off, Math.min(16, end - off)), 0, end - off);
  let moov = null;
  for (let at = 0, n = 0; at + 8 <= fileSize && n < TOP_BOXES; n++) {
    const h = await headAt(at, fileSize);
    if (!h)
      break;
    if (h.type === 'moov') {
      moov = { at: at + h.head, end: at + h.size };
      break;
    }
    at += h.size;
  }
  if (!moov)
    bad('no moov');
  let movieScale = 0;
  let track = null;
  let tag = null;
  for (let at = moov.at, n = 0; at + 8 <= moov.end && n < TOP_BOXES; n++) {
    if (track && !has(at, Math.min(16, moov.end - at)))
      break;
    const h = await headAt(at, moov.end);
    if (!h)
      break;
    const body = at + h.head;
    const size = h.size - h.head;
    if (h.type === 'mvhd' && size >= 24) {
      const b = await get(body, 24);
      movieScale = u32(b, b[0] === 1 ? 20 : 12);
    } else if (h.type === 'trak' && !track) {
      if (h.size > TRAK_MAX)
        bad('track too large');
      track = sound(await get(body, size), movieScale, fileSize);
    } else if (h.type === 'udta' && has(body, size)) {
      tag = gapless(await get(body, size));
    }
    at += h.size;
  }
  if (!track)
    bad('no sound track');
  trim(track, tag);
  return track;
}
