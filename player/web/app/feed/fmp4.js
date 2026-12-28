const BLOCK = 4096;
const BLOCK_MIN = 16;
const TYPES = { mp3: 0x6b, aac: 0x40 };
const DEPTH_BITS = { 16: 4, 24: 6, 32: 7 };
const VERBATIM = 2;

const whole = (depth) => Math.ceil(depth / 8) * 8;

function crcTable(poly, bits) {
  const top = 1 << bits - 1;
  const mask = 2 ** bits - 1;
  return Uint16Array.from({ length: 256 }, (_, i) => {
    let v = i << bits - 8;
    for (let k = 0; k < 8; k++)
      v = (v & top ? v << 1 ^ poly : v << 1) & mask;
    return v;
  });
}

export const CRC8 = crcTable(0x07, 8);
const CRC16 = crcTable(0x8005, 16);

const be = (v, n) => Array.from({ length: n }, (_, i) => Math.floor(v / 2 ** (8 * (n - 1 - i))) & 255);
const text = (s) => [...s].map((c) => c.charCodeAt(0));

function box(type, ...parts) {
  const body = parts.flat();
  return [...be(body.length + 8, 4), ...text(type), ...body];
}

const full = (type, version, flags, ...parts) => box(type, version, be(flags, 3), ...parts);
const MATRIX = [65536, 0, 0, 0, 65536, 0, 0, 0, 1073741824].flatMap((v) => be(v, 4));
const zeros = (n) => Array(n).fill(0);

function entryRate(rate) {
  for (let k = 1; k <= 64; k++)
    if (rate % k === 0 && rate / k < 65536)
      return rate / k;
  return 65535;
}

function lossySetup(kind, own) {
  const part = (type, ...b) => [type, b.flat().length, ...b.flat()];
  const more = own ? part(5, [...own]) : [];
  return full('esds', 0, 0, part(3, zeros(3), part(4, TYPES[kind], 0x15, zeros(11), more), part(6, 2)));
}

function flacSetup({ rate, channels, depth, length, info }) {
  const packed = rate * 4096 + (channels - 1) * 512 + (whole(depth) - 1) * 16;
  const stream = info ? [...info] : [
    ...be(BLOCK_MIN, 2), ...be(BLOCK + BLOCK_MIN, 2), ...zeros(6),
    ...be(packed + Math.floor(length / 2 ** 32) % 16, 4), ...be(length % 2 ** 32, 4), ...zeros(16),
  ];
  return full('dfLa', 0, 0, 0x80, be(stream.length, 3), stream);
}

export function init(c) {
  const { rate, channels } = c;
  const lossy = c.kind in TYPES;
  const entry = box(lossy ? 'mp4a' : 'fLaC', zeros(6), be(1, 2), zeros(8), be(channels, 2), be(whole(c.depth), 2),
    zeros(4), be(entryRate(c.clock || rate) * 65536, 4), lossy ? lossySetup(c.kind, c.setup) : flacSetup(c));
  const table = box('stbl', full('stsd', 0, 0, be(1, 4), entry), full('stts', 0, 0, zeros(4)),
    full('stsc', 0, 0, zeros(4)), full('stsz', 0, 0, zeros(8)), full('stco', 0, 0, zeros(4)));
  const media = box('mdia', full('mdhd', 0, 0, zeros(8), be(rate, 4), zeros(4), be(0x55c4, 2), zeros(2)),
    full('hdlr', 0, 0, zeros(4), text('soun'), zeros(13)),
    box('minf', full('smhd', 0, 0, zeros(4)), box('dinf', full('dref', 0, 0, be(1, 4), full('url ', 0, 1))), table));
  const track = box('trak', full('tkhd', 0, 3, zeros(8), be(1, 4), zeros(8), zeros(8), zeros(4), be(256, 2), zeros(2),
    MATRIX, zeros(8)), media);
  return Uint8Array.from([
    ...box('ftyp', text('isom'), be(512, 4), text('isomiso5')),
    ...box('moov', full('mvhd', 0, 0, zeros(8), be(rate, 4), zeros(4), be(65536, 4), be(256, 2), zeros(10), MATRIX,
      zeros(24), be(2, 4)), track, box('mvex', full('trex', 0, 0, be(1, 4), be(1, 4), zeros(12)))),
  ]);
}

function coded(v) {
  if (v < 128)
    return [v];
  let n = 2;
  while (n < 7 && v >= 2 ** (5 * n + 1))
    n++;
  const out = [];
  for (let i = 0; i < n - 1; i++, v = Math.floor(v / 64))
    out.unshift(128 | v % 64);
  return [256 - 2 ** (8 - n) | v, ...out];
}

export function sum(b, from, to, v = 0) {
  for (let i = from; i < to; i++)
    v = (v << 8 ^ CRC16[v >> 8 ^ b[i]]) & 0xffff;
  return v;
}

function cutsOf(count) {
  const cuts = [];
  for (let at = 0; at < count;) {
    const n = count - at < BLOCK + BLOCK_MIN ? count - at : BLOCK;
    cuts.push(n);
    at += n;
  }
  return cuts;
}

export function quiet({ at, n, channels, depth }) {
  let time = at;
  return cutsOf(n).map((size) => {
    const b = new Uint8Array(24 + channels * (whole(depth) / 8 + 1));
    const flat = Array.from({ length: channels }, () => null);
    const end = frame(b, 0, flat, 0, size, depth, time);
    time += size;
    return { n: size, b: b.subarray(0, end) };
  });
}

function frame(out, at, chans, from, n, depth, time) {
  const begin = at;
  const wide = whole(depth);
  const up = wide - depth;
  const head = [0xff, 0xf9, 0x70, chans.length - 1 << 4 | DEPTH_BITS[wide] << 1, ...coded(time), ...be(n - 1, 2)];
  let crc = 0;
  for (const v of head) {
    out[at++] = v;
    crc = CRC8[crc ^ v];
  }
  out[at++] = crc;
  for (const x of chans) {
    if (!x) {
      at += 1 + wide / 8;
      continue;
    }
    out[at++] = VERBATIM;
    for (let i = from; i < from + n; i++) {
      const v = x[i] << up;
      if (wide === 32)
        out[at++] = v >> 24;
      if (wide > 16)
        out[at++] = v >> 16;
      out[at++] = v >> 8;
      out[at++] = v;
    }
  }
  const crc16 = sum(out, begin, at);
  out[at++] = crc16 >> 8;
  out[at++] = crc16;
  return at;
}

export function segment({ seq, time, chans, count, depth }) {
  const cuts = cutsOf(count);
  const data = new Uint8Array(cuts.length * 24 + (count * whole(depth) / 8 + cuts.length) * chans.length);
  const sizes = [];
  let at = 0;
  let from = 0;
  for (const n of cuts) {
    const next = frame(data, at, chans, from, n, depth, time + from);
    sizes.push(next - at);
    at = next;
    from += n;
  }
  return wrap({ seq, time, cuts, sizes, data: data.subarray(0, at) });
}

export function wrap({ seq, time, cuts, sizes, data }) {
  const moof = (offset) => box('moof', full('mfhd', 0, 0, be(seq, 4)), box('traf', full('tfhd', 0, 0x20000, be(1, 4)),
    full('tfdt', 1, 0, be(time, 8)),
    full('trun', 0, 0x301, be(cuts.length, 4), be(offset, 4),
      cuts.flatMap((n, i) => [...be(n, 4), ...be(sizes[i], 4)]))));
  const head = moof(moof(0).length + 8);
  const out = new Uint8Array(head.length + 8 + data.length);
  out.set(head);
  out.set([...be(data.length + 8, 4), ...text('mdat')], head.length);
  out.set(data, head.length + 8);
  return out;
}
