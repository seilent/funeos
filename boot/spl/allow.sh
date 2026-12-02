#!/usr/bin/env bash
set -euo pipefail

out=${1:-}
[[ -n $out && -d $out ]] || { echo "usage: boot/spl/allow.sh <out/spl dir> <unit record>..." >&2; exit 2; }
shift

die() {
    echo "boot/spl/allow.sh: $*" >&2
    exit 1
}

urec() {
    [[ $(grep -c "^$2 " "$1") -le 1 ]] || die "$1 repeats $2"
    sed -n "s/^$2 //p" "$1"
}

tablefp() {
    while read -r kw name off size _; do
        [[ $kw = part ]] || continue
        printf '%d\t%s:0x%x:0x%x\n' "$((off))" "$name" "$((off))" "$((size))"
    done < "$1" | sort -n | cut -f2- | paste -sd ';' - | tr -d '\n' | sha256sum | cut -c1-16
}

md5of() {
    md5sum < "$1" | cut -d ' ' -f 1
}

work=$(mktemp)
trap 'rm -f "$work"' EXIT

for s in spin wdt hib; do
    f=$out/$s/spl.md5
    [[ -f $f ]] || continue
    m=$(cat "$f")
    for b in r1 v1; do
        printf '%s %s %s stage:%s:%s/spl.md5\n' "$m" "$s" "$b" "$s" "$s" >> "$work"
    done
done

for rec in "$@"; do
    [[ -f $rec ]] || die "no unit record $rec"
    b=$(urec "$rec" board)
    serial=$(urec "$rec" serial)
    dmd5=$(urec "$rec" dump)
    [[ $b = r1 || $b = v1 ]] || die "$rec board $b is not r1 or v1"
    [[ -n $serial ]] || die "$rec has no serial"
    [[ $dmd5 =~ ^[0-9a-f]{32}$ ]] || die "$rec dump md5 is not 32 hex"
    printf '%s stock %s stock:%s:%s\n' "$dmd5" "$b" "$serial" "$dmd5" >> "$work"
    cimg=$out/$b/block0.bin
    if [[ -f $cimg && -f $out/$b/spl.md5 ]]; then
        printf '%s ours %s ours:%s:%s\n' "$(md5of "$cimg")" "$b" "$b" "$(cat "$out/$b/spl.md5")" >> "$work"
    fi
    rimg=$out/repair-$b/spl.bin
    if [[ -f $rimg ]]; then
        printf '%s repair %s repair:%s:%s\n' "$(md5of "$rimg")" "$b" "$serial" "$(tablefp "$rec")" >> "$work"
    fi
done

sort -u "$work" > "$out/allow.txt"
echo "boot/spl/allow.sh: wrote $out/allow.txt, $(wc -l < "$out/allow.txt") entries"
