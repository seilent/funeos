#!/usr/bin/env bash
set -euo pipefail

svg=$1 out=$2
sizes=(16 20 24 32 40 48 64 256)
tmp=$(mktemp -d)
trap 'rm -rf "${tmp:?}"' EXIT
pngs=()
for s in "${sizes[@]}"; do
    rsvg-convert -w "$s" -h "$s" -o "$tmp/$s.png" "$svg"
    pngs+=("$tmp/$s.png")
done
magick "${pngs[@]}" -strip -define icon:png-compression-size=256 "$out/funeos.ico"
echo "funeos.ico from $svg at ${sizes[*]} px, md5 $(md5sum "$out/funeos.ico" | cut -d' ' -f1)"
