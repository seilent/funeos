const HEAD = 65536;

export function reach(read, size) {
  let held = { off: 0, b: new Uint8Array(0) };
  const has = (off, n) => off >= held.off && off + n <= held.off + held.b.length;
  const get = async (off, n) => {
    if (!has(off, n))
      held = { off, b: await read(off, Math.min(Math.max(n, HEAD), size - off)) };
    if (!has(off, n))
      throw new Error('file ends early');
    return held.b.subarray(off - held.off, off - held.off + n);
  };
  return { has, get };
}
