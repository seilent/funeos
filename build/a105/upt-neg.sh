#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
s=$work/a105-fw
n=$work/a105-fw-uneg
o=$work/out/a105
u=$work/out/a105.upt
[[ -f $u && -f $s/a105.files ]] || { echo "a105-upt-neg: no $u or $s/a105.files, run build/a105/fw.sh all" >&2; exit 2; }
cp "$u" "$u.keep"
cp "$o/build.txt" "$o/build.txt.keep"
pass=0 fail=0

restore() {
    cp "$u.keep" "$u"
    cp "$o/build.txt.keep" "$o/build.txt"
    rm -rf "${n:?}"
}

run() {
    local what=$1 want=$2 out rc=0
    shift 2
    out=$(env "$@" "$repo/build/a105/fw.sh" verify 2>&1) || rc=$?
    if ((rc != 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $what: $(grep -F -m 1 -- "$want" <<< "$out")"
        pass=$((pass + 1))
    else
        echo "FAIL $what"
        tail -3 <<< "$out"
        fail=$((fail + 1))
    fi
    restore
}

edit() {
    python3 - "$u" "$@" <<'EOF'
import struct, sys, zlib
path, how = sys.argv[1], sys.argv[2]
d = bytearray(open(path, "rb").read())
if how == "byte":
    off, size = struct.unpack_from("<QQ", d, 24 + 64 + 16)
    d[off + size // 2] ^= 0x40
elif how == "count":
    struct.pack_into("<I", d, 12, 3)
    struct.pack_into("<I", d, 4092, zlib.crc32(bytes(d[:4092])))
open(path, "wb").write(bytes(d))
EOF
}

clean() {
    python3 - "$repo/build/sign" "$1" "$2" <<'EOF'
import glob, sys
root, src, dst = sys.argv[1:4]
d = open(src, "rb").read()
for pub in glob.glob(root + "/*/test/*.pub"):
    point = bytes.fromhex(open(pub).read().strip())
    d = d.replace(point, bytes(len(point)))
d = d.replace(b"/dev/updstop", b"/dev/updst0p")
open(dst, "wb").write(d)
EOF
}

keyed() {
    local man=$1 path=$2 add=${3:-key} b src
    rm -rf "${n:?}"
    cp -a "$s" "$n"
    mkdir -p "$n/neg"
    echo 1000000 > "$n/neg/seq"
    awk '$1 ~ /^\.\/usr\/bin\/funeos/ && $2 == "f" {print $1, $5}' "$n/$man" > "$n/neg.bins"
    grep -q "^\./$path " "$n/neg.bins" || { echo "a105-upt-neg: no $path in $man" >&2; return 1; }
    while read -r b src; do
        clean "$src" "$n/neg/${b##*/}"
    done < "$n/neg.bins"
    if [[ $add == key ]]; then
        python3 -c 'import sys; open(sys.argv[2], "ab").write(bytes.fromhex(open(sys.argv[1]).read().strip()))' \
            "$(ls "$repo"/build/sign/fw-keys/test/*.pub | head -n 1)" "$n/neg/${path##*/}"
    else
        printf '/dev/updstop' >> "$n/neg/${path##*/}"
    fi
    awk -v d="$n/neg" -v q="$n/neg/seq" '
        $1 ~ /^\.\/usr\/bin\/funeos/ && $2 == "f" {b = $1; sub(/.*\//, "", b); $5 = d "/" b}
        $1 == "./etc/funeos/seq" {$5 = q} {print}' "$n/$man" > "$n/$man.new"
    mv "$n/$man.new" "$n/$man"
}

edit byte
run "a dtbo byte in the container differs from dtbo.img" "entry dtbo differs from dtbo.img"
edit count
run "a container with 3 entries" "entry count 3"
sed -i '/^upt /d' "$o/build.txt"
run "a container absent from build.txt" "build.txt has no a105.upt line"
rm -f "$u"
run "no container" "a105.upt"
for c in "a105.files usr/bin/funeos" "a105.files usr/bin/funeos-fwsig" "a105.files usr/bin/funeos-abrefill" \
    "ramdisk.files usr/bin/funeos" "ramdisk-b.files usr/bin/funeos"; do
    set -- $c
    keyed "$1" "$2"
    run "seq 1000000 with a test key point in $1 $2" "$n/neg/${2##*/} carries the test key" FUNEOS_A105_SCRATCH="$n"
done
keyed ramdisk-b.files usr/bin/funeos stop
run "seq 1000000 with the update debug stops in ramdisk-b.files usr/bin/funeos" \
    "ramdisk-b.files: release seq 1000000 with the update debug stops in a binary" FUNEOS_A105_SCRATCH="$n"
rm -f "$u.keep" "$o/build.txt.keep"
if "$repo/build/a105/fw.sh" verify > /dev/null 2>&1; then
    echo "PASS untouched"
    pass=$((pass + 1))
else
    echo "FAIL untouched"
    fail=$((fail + 1))
fi
echo "uptneg: $pass passed, $fail failed"
((fail == 0))
