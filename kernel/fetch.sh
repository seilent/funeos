#!/usr/bin/env bash
set -euo pipefail

cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
dst=$cache/ingenic
name=ingenic-linux-kernel4.4.94-x1600-v6.0-20240606.tar.bz2
url=ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/01_ingenic-linux-kernel4.4.94-x1600-v6.0-20240606/$name
user=ingenic_public:BFdg2f9B12
total=1060590289
sha=3e8c101b7c12667dcfed888e2eda63cfa833c6e20f22569e2b646c40f8523641
n=${FUNEOS_FETCH_PARTS:-16}

mkdir -p "$dst"
cd "$dst"
if [[ -f $name ]] && echo "$sha  $name" | sha256sum -c --status; then
    echo "kernel/fetch.sh: $dst/$name sha256 ok"
    exit 0
fi
part=$(( (total + n - 1) / n ))
seg() {
    local i=$1 a b want have p t
    a=$(( i * part ))
    b=$(( a + part - 1 ))
    (( b < total )) || b=$(( total - 1 ))
    want=$(( b - a + 1 ))
    p=$name.part.$(printf %02d "$i")
    for t in $(seq 1 50); do
        have=$(stat -c %s "$p" 2> /dev/null || echo 0)
        (( have <= want )) || { rm -f "$p"; have=0; }
        (( have < want )) || break
        curl -s --speed-limit 1000 --speed-time 60 -u "$user" -r "$(( a + have ))-$b" "$url" >> "$p" || true
    done
    have=$(stat -c %s "$p" 2> /dev/null || echo 0)
    (( have == want )) || { echo "kernel/fetch.sh: part $i has $have of $want bytes" >&2; return 1; }
}
pids=()
for i in $(seq 0 $(( n - 1 ))); do
    seg "$i" &
    pids+=($!)
done
ok=1
for p in "${pids[@]}"; do
    wait "$p" || ok=0
done
(( ok )) || exit 1
for i in $(seq 0 $(( n - 1 ))); do
    cat "$name.part.$(printf %02d "$i")"
done > "$name.tmp"
echo "$sha  $name.tmp" | sha256sum -c --status || { echo "kernel/fetch.sh: sha256 mismatch, parts kept for a retry" >&2; exit 1; }
mv "$name.tmp" "$name"
rm -f "$name".part.*
echo "kernel/fetch.sh: $dst/$name sha256 ok"
