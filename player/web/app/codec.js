import { can, warm } from './alac/alacfeed.js';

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

export function fed(m, probe) {
  return m === mime(2) && probe.canPlayType(m) === '' && can();
}

export function blocked(codec, probe) {
  if (!codec)
    return false;
  const m = mime(codec);
  if (!m || !probe)
    return true;
  if (!fed(m, probe))
    return probe.canPlayType(m) === '';
  warm();
  return false;
}
