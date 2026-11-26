#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 3)) || { echo "usage: tlspad.sh READELF FILE NAME" >&2; exit 2; }
re=$1 f=$2 n=$3
[[ -x $re && -f $f ]] || { echo "tlspad.sh: no $re or no $f" >&2; exit 2; }
tls=$("$re" -lW "$f" | awk '$1 == "TLS" {print $3, $NF}')
[[ $tls =~ ^0x[0-9a-f]+\ 0x[0-9a-f]+$ ]] || { echo "tlspad.sh: $n: want one PT_TLS header, have [$tls]" >&2; exit 1; }
read -r vaddr align <<< "$tls"
mapfile -t pads < <("$re" -sW "$f" | awk '$4 == "TLS" && $8 ~ /g_tls_pad/ {print $2, $3}')
((${#pads[@]} == 1)) || { echo "tlspad.sh: $n: want one g_tls_pad TLS symbol, have ${#pads[@]}" >&2; exit 1; }
read -r value size <<< "${pads[0]}"
((align > 0)) || align=1
base=$((16 + ((vaddr - 16) & (align - 1))))
pad=$((16#$value))
off=$((40 - base - pad))
if ((off < 0 || off + 8 > size)); then
    echo "tlspad.sh: $n: tls guard offset $off, want 0 to $((size - 8)) (g_tls_pad at $pad of the TLS block at tp+$base," \
        "PT_TLS align $((align)))" >&2
    exit 1
fi
echo "tlspad.sh: $n: tls guard offset $off"
