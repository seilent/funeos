import { can, warm } from './feed/feed.js';

const CODECS = [
  ['', ''],
  ['FLAC', 'audio/flac'],
  ['ALAC', 'audio/mp4; codecs="alac"'],
  ['MP3', 'audio/mpeg'],
  ['AAC', 'audio/mp4; codecs="mp4a.40.2"'],
  ['WAV', 'audio/wav'],
  ['APE', ''],
  ['DSD', ''],
  ['DSD', ''],
  ['Vorbis', 'audio/ogg; codecs="vorbis"'],
  ['Opus', 'audio/ogg; codecs="opus"'],
  ['WavPack', ''],
  ['AIFF', 'audio/aiff'],
  ['CAF', 'audio/x-caf'],
];

export function name(codec) {
  return (CODECS[codec] || CODECS[0])[0];
}

export function mime(codec) {
  return (CODECS[codec] || CODECS[0])[1];
}

const FED = new Map([[1, 'flac'], [2, 'alac'], [3, 'mp3'], [4, 'aac'], [5, 'pcm'], [12, 'pcm']]
  .map(([c, kind]) => [mime(c), kind]));
const WEBKIT = /^Apple/.test(navigator.vendor);
const known = new Map();

function plays(m, probe) {
  if (!known.has(m))
    known.set(m, probe.canPlayType(m) !== '');
  return known.get(m);
}

export function fed(m, probe) {
  const own = plays(m, probe) && (m === mime(2) || WEBKIT);
  return FED.has(m) && !own && can(FED.get(m)) ? FED.get(m) : '';
}

export function blocked(codec, probe) {
  if (!codec)
    return false;
  const m = mime(codec);
  if (!m || !probe)
    return true;
  if (!fed(m, probe))
    return !plays(m, probe);
  warm();
  return false;
}
