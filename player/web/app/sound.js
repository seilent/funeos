const BLEND_S = 0.05;
const DONE_MS = 80;

export function volumeGain(n) {
  return n <= 0 ? 0 : 10 ** ((n >= 34 ? (n - 100) / 2 : n - 67) / 20);
}

function link(...nodes) {
  for (let i = 1; i < nodes.length; i++)
    nodes[i - 1].connect(nodes[i]);
}

function gain(ctx, v) {
  const g = ctx.createGain();
  g.gain.value = v;
  return g;
}

export function width(ctx, percent) {
  const den = percent > 100 ? 2 * percent : 200;
  const own = (100 + percent) / den;
  const other = (100 - percent) / den;
  const split = ctx.createChannelSplitter(2);
  const join = ctx.createChannelMerger(2);
  const nodes = [split, join];
  for (let c = 0; c < 2; c++)
    for (let to = 0; to < 2; to++) {
      const g = gain(ctx, c === to ? own : other);
      split.connect(g, c);
      g.connect(join, 0, to);
      nodes.push(g);
    }
  return { in: split, out: join, nodes };
}

export class Stage {
  constructor(ctx) {
    this.ctx = ctx;
    this.in = gain(ctx, 1);
    this.out = gain(ctx, 1);
    this.key = '';
    this.want = null;
    this.busy = false;
    this.now = this.enter([], 1);
  }

  enter(parts, share) {
    const fade = gain(this.ctx, share);
    let at = this.in;
    for (const p of parts) {
      at.connect(p.in);
      at = p.out;
    }
    link(at, fade, this.out);
    return { first: parts.length ? parts[0].in : fade, fade, nodes: [...parts.flatMap((p) => p.nodes), fade] };
  }

  set(key, build) {
    this.want = key === this.key ? null : { key, build };
    if (!this.busy)
      this.turn();
  }

  turn() {
    const w = this.want;
    if (!w)
      return;
    this.want = null;
    this.busy = true;
    this.key = w.key;
    const old = this.now;
    this.now = this.enter(w.build(), 0);
    const t = this.ctx.currentTime;
    for (const [side, from] of [[this.now, 0], [old, 1]]) {
      side.fade.gain.setValueAtTime(from, t);
      side.fade.gain.linearRampToValueAtTime(1 - from, t + BLEND_S);
    }
    const end = () => {
      if (this.ctx.state === 'running' && this.ctx.currentTime < t + BLEND_S) {
        setTimeout(end, DONE_MS);
        return;
      }
      this.in.disconnect(old.first);
      for (const n of old.nodes)
        n.disconnect();
      this.busy = false;
      this.turn();
    };
    setTimeout(end, DONE_MS);
  }
}
