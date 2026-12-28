import { open as openMp4 } from './mp4.js';

const LOW = 2;
const AAC = 0x40;
const MOST = 8192;
const FRAME = 1024;
const SBR_MAX = 24000;
const RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350];

function* parts(b, at, end) {
  while (at + 2 <= end) {
    const type = b[at++];
    let n = 0;
    let c;
    do {
      c = b[at++];
      n = n << 7 | c & 127;
    } while (c & 128 && at < end);
    yield { type, at, end: Math.min(at + n, end) };
    at += n;
  }
}

export function config(b) {
  for (const es of parts(b, 4, b.length)) {
    if (es.type !== 3)
      continue;
    const flags = b[es.at + 2];
    const at = es.at + 3 + (flags & 128 ? 2 : 0) + (flags & 64 ? 1 + b[es.at + 3] : 0) + (flags & 32 ? 2 : 0);
    for (const d of parts(b, at, es.end)) {
      if (d.type !== 4 || b[d.at] !== AAC)
        continue;
      for (const x of parts(b, d.at + 13, d.end)) {
        const setup = b.slice(x.at, x.end);
        const rate = RATES[(setup[0] & 7) << 1 | setup[1] >> 7];
        const channels = setup[1] >> 3 & 15;
        if (x.type === 5 && setup[0] >> 3 === LOW && rate && channels)
          return { rate, channels: channels === 7 ? 8 : channels, setup, most: MOST };
      }
    }
  }
  return null;
}

class Frames {
  constructor(t) {
    this.t = t;
  }

  reset(at, off) {
    this.list = this.t.from(this.t.packetAt(at).i);
    this.p = null;
    this.off = off;
  }

  begin(off) {
    this.off = off;
  }

  next(b) {
    this.p = this.p || this.list.next().value;
    const { p, t } = this;
    if (!p)
      return null;
    const skip = p.off - this.off;
    if (skip < 0)
      throw new Error(`packet ${p.i} is out of order`);
    if (skip + p.size > b.length)
      return null;
    const run = t.runs.findLast((r) => r.packets <= p.i);
    const n = p.i === t.packets - 1 ? Math.max(run.each, t.runs[0].each) : run.each;
    this.off = p.off + p.size;
    this.p = null;
    return { skip, at: run.time + (p.i - run.packets) * run.each, n, size: p.size };
  }
}

export async function open(read, size) {
  const t = await openMp4(read, size, 'mp4a').catch(() => null);
  if (!t)
    return null;
  const { channels, rate, setup } = t.config;
  if (rate <= SBR_MAX && (t.scale === 2 * rate || t.runs[0].each === 2 * FRAME))
    return null;
  return { rate: t.scale, clock: rate, channels, depth: 16, setup, most: MOST,
    lead: t.start, length: t.length, guess: 0,
    pre: 2 * FRAME, trim: true, loose: !t.cut, frames: new Frames(t),
    async place(target) {
      const p = t.packetAt(target);
      return { at: p.time, off: t.at(p.i).off };
    } };
}
