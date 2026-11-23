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

export function blocked(codec, probe) {
  if (!codec)
    return false;
  const m = mime(codec);
  return !m || !probe || probe.canPlayType(m) === '';
}
