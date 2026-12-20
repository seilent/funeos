#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

die() {
    echo "m500 kernel kmi.sh: $*" >&2
    exit 1
}

[[ $# == 3 ]] || { echo "usage: kmi.sh SYMVERS MODS OUT (OUT a fresh dir)" >&2; exit 2; }
sv=$1
mods=$2
o=$3
[[ -f $sv ]] || die "no $sv"
[[ -d $mods ]] || die "no module dir $mods"
[[ ! -e $o ]] || die "$o exists, give a fresh dir"
mkdir -p "$o"
find "$mods" -name '*.ko' | sort > "$o/kos.txt"
n=$(wc -l < "$o/kos.txt")
((n > 0)) || die "no .ko under $mods"
echo "modules $n, $(sed 's|.*/||' "$o/kos.txt" | sort -u | wc -l) names"
while read -r k; do
    modprobe --dump-modversions "$k" | sed "s|\$|\t${k##*/}|"
done < "$o/kos.txt" | sort -u > "$o/imports.txt"
while read -r k; do
    readelf -p __ksymtab_strings "$k" 2> /dev/null | sed -n 's/^ *\[ *[0-9a-f]*\]  //p'
done < "$o/kos.txt" | sort -u > "$o/vendor-exports.txt"
awk -F'\t' '{print $2 "\t" $1}' "$sv" | sort -u > "$o/gki.txt"
echo "imports $(wc -l < "$o/imports.txt"), vendor exports $(wc -l < "$o/vendor-exports.txt"), kernel symbols $(wc -l < "$o/gki.txt")"
awk -F'\t' -v G="$o/gki.txt" -v V="$o/vendor-exports.txt" '
BEGIN {
    while ((getline l < G) > 0) { split(l, a, "\t"); x = a[2]; sub(/^0x0*/, "", x); g[a[1]] = x }
    while ((getline l < V) > 0) v[l] = 1
}
{
    crc = $1; sub(/^0x0*/, "", crc); sym = $2; mod = $3
    if (sym in g) {
        if (g[sym] == crc) ok[sym] = 1
        else { bad[sym] = bad[sym] " " mod; badc[sym] = crc " kernel " g[sym] }
    } else if (sym in v) ven[sym] = 1
    else miss[sym] = miss[sym] " " mod
}
END {
    n = 0; for (s in ok) n++; print "match " n
    n = 0; for (s in ven) n++; print "vendor exported " n
    n = 0; for (s in bad) n++; print "crc mismatch " n
    n = 0; for (s in miss) n++; print "absent " n
    for (s in bad) print "MISMATCH " s " " badc[s] " in" bad[s] > "/dev/stderr"
    for (s in miss) print "ABSENT " s " in" miss[s] > "/dev/stderr"
}' "$o/imports.txt" 2> "$o/detail.txt" | tee "$o/counts.txt"
grep -m 15 . "$o/detail.txt" | cut -c1-200 || true
grep -qx 'crc mismatch 0' "$o/counts.txt" && grep -qx 'absent 0' "$o/counts.txt" ||
    die "the vendor modules under $mods do not all match $sv, $o/detail.txt"
echo "every vendor module import matches $sv"
