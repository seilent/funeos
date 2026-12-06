#!/usr/bin/env bash
set -euo pipefail

png=$1 out=$2
sizes=(16 20 24 32 40 48 64 256)
tmp=$(mktemp -d)
trap 'rm -rf "${tmp:?}"' EXIT
magick "$png" -trim +repage "$tmp/trim.png"
read -r w h < <(magick identify -format '%w %h\n' "$tmp/trim.png")
s=$(((w > h ? w : h) * 108 / 100))
magick "$tmp/trim.png" -background none -gravity center -extent "${s}x${s}" "$tmp/square.png"
pngs=()
for z in "${sizes[@]}"; do
    magick "$tmp/square.png" -resize "${z}x${z}" -strip "$tmp/$z.png"
    pngs+=("$tmp/$z.png")
done
magick "${pngs[@]}" -strip -define icon:png-compression-size=256 "$out/funeos.ico"
echo "funeos.ico from $png at ${sizes[*]} px, md5 $(md5sum "$out/funeos.ico" | cut -d' ' -f1)"
