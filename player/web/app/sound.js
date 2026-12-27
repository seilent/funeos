export function volumeGain(n) {
  return n <= 0 ? 0 : 10 ** ((n >= 34 ? (n - 100) / 2 : n - 67) / 20);
}
