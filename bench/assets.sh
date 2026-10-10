#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "usage: assets.sh SOURCE.flac [OUT_DIR]" >&2
    exit 2
fi
src=$1
out=${2:-$(cd "$(dirname "$0")" && pwd)/out}
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}

font_url=https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip
font_sha=3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423

dur=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$src")
awk -v d="$dur" 'BEGIN {exit !(d >= 75)}' || { echo "assets.sh: $src is ${dur}s, need at least 75s" >&2; exit 1; }
ffprobe -v error -select_streams v -show_entries stream=index -of csv=p=0 "$src" | grep -q . \
    || { echo "assets.sh: $src has no embedded cover" >&2; exit 1; }

mkdir -p "$out/fonts" "$cache"
ffmpeg -v error -y -ss 30 -t 45 -i "$src" -af volume=-12dB -ac 2 -ar 44100 -sample_fmt s16 -c:a flac "$out/a44.flac"
ffmpeg -v error -y -ss 30 -t 45 -i "$src" -af volume=-12dB -ac 2 -ar 96000 -sample_fmt s32 -bits_per_raw_sample 24 \
    -c:a flac "$out/a96.flac"

cover=$(mktemp --suffix=.jpg)
trap 'rm -f "$cover"' EXIT
ffmpeg -v error -y -i "$src" -an -frames:v 1 -c:v copy "$cover"
for s in 600 1200; do
    magick "$cover" -resize "${s}x${s}^" -gravity center -extent "${s}x${s}" -quality 90 "$out/art$s.jpg"
done

zip=$cache/Selawik_Release.zip
if [[ ! -f $zip ]] || ! echo "$font_sha  $zip" | sha256sum -c --status; then
    curl -sSfL -o "$zip.part" "$font_url"
    echo "$font_sha  $zip.part" | sha256sum -c --status || { echo "assets.sh: Selawik sha256 mismatch" >&2; exit 1; }
    mv "$zip.part" "$zip"
fi
unzip -o -q -j "$zip" "*selawk.ttf" "*selawksl.ttf" -d "$out/fonts"
echo "assets.sh: $out"
