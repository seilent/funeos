#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
s=$work/a105-fw
n=$work/a105-fw-uneg
o=$work/out/a105
u=$work/out/a105.upt
missing() {
    echo "a105-upt-neg: $1" >&2
    echo "uptneg: 0 passed, 1 failed"
    exit 2
}

[[ -f $u && -f $s/a105.files ]] || missing "no $u or $s/a105.files, run build/a105/fw.sh all"
k=$(mktemp -d) || missing "no scratch dir"
cp "$u" "$k/upt" && cp "$o/build.txt" "$k/build.txt" && { [[ ! -f $u.sig ]] || cp "$u.sig" "$k/sig"; } ||
    { rm -rf "${k:?}"; missing "$u, $u.sig or $o/build.txt not copied"; }
pass=0 fail=0 step=verify
p=${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105
tc=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$p/a64/funeos") ||
    { rm -rf "${k:?}"; missing "keys.py --trust refuses the build's a64/funeos"; }

restore() {
    cp "$k/upt" "$u" && cp "$k/build.txt" "$o/build.txt" && rm -rf "${n:?}" &&
        if [[ -f $k/sig ]]; then cp "$k/sig" "$u.sig"; else rm -f "${u:?}.sig"; fi
}
trap 'restore && rm -rf "${k:?}" || echo "a105-upt-neg: restore failed, copies in $k" >&2' EXIT

run() {
    local what=$1 want=$2 out rc=0
    shift 2
    out=$(env "$@" "$repo/build/a105/fw.sh" "$step" 2>&1) || rc=$?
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
if how in ("byte", "byte004"):
    off, size = struct.unpack_from("<QQ", d, 24 + 64 * (1 if how == "byte" else 2) + 16)
    d[off + size // 2] ^= 0x40
elif how.startswith("count"):
    struct.pack_into("<I", d, 12, int(how[5:]))
elif how == "version":
    struct.pack_into("<I", d, 8, 1)
elif how == "order":
    d[88:152], d[152:216] = d[152:216], d[88:152]
elif how == "cmagic":
    d[408:416] = b"FNA105C2"
elif how.startswith("clen"):
    d[408:416] = b"FNA105C1"
    struct.pack_into("<I", d, 416, int(how[4:]))
elif how == "cafter":
    n = struct.unpack_from("<I", d, 416)[0] or 1
    d[408:416] = b"FNA105C1"
    struct.pack_into("<I", d, 416, n)
    d[420 + n] = 0x41
elif how == "cline":
    t = b"v0.6.0 " + b"x" * 41 + b"\n"
    d[408:4092] = b"FNA105C1" + struct.pack("<I", len(t)) + t + bytes(3672 - len(t))
if how != "byte" and how != "byte004":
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
    local man=$1 path=$2 add=${3:-key} seq=${4:-1000000} b src
    rm -rf "${n:?}"
    cp -a "$s" "$n"
    mkdir -p "$n/neg"
    echo "$seq" > "$n/neg/seq"
    awk '$1 ~ /^\.\/usr\/bin\/funeos/ && $2 == "f" {print $1, $5}' "$n/$man" > "$n/neg.bins"
    grep -q "^\./$path " "$n/neg.bins" || { echo "a105-upt-neg: no $path in $man" >&2; return 1; }
    while read -r b src; do
        clean "$src" "$n/neg/${b##*/}"
    done < "$n/neg.bins"
    if [[ $add == key ]]; then
        python3 -c 'import sys; open(sys.argv[2], "ab").write(bytes.fromhex(open(sys.argv[1]).read().strip()))' \
            "$(ls "$repo"/build/sign/fw-keys/test/*.pub | head -n 1)" "$n/neg/${path##*/}"
    elif [[ $add == stop ]]; then
        printf '/dev/updstop' >> "$n/neg/${path##*/}"
    fi
    awk -v d="$n/neg" -v q="$n/neg/seq" '
        $1 ~ /^\.\/usr\/bin\/funeos/ && $2 == "f" {b = $1; sub(/.*\//, "", b); $5 = d "/" b}
        $1 == "./etc/funeos/seq" {$5 = q} {print}' "$n/$man" > "$n/$man.new"
    mv "$n/$man.new" "$n/$man"
}

edit byte
run "a dtbo byte in the container differs from dtbo.img" "entry dtbo differs from dtbo.img"
edit byte004
run "a dtbo-004 byte in the container differs from dtbo-004.img" "entry dtbo-004 differs from dtbo-004.img"
edit count4
run "a container with 4 entries" "entry count 4"
edit count6
run "a container with 6 entries" "entry count 6"
edit version
run "a version 1 container" "version 1, entry count 5"
edit order
run "dtbo-004 before dtbo" "entry 1 is b'dtbo-004"
edit cmagic
run "a change block magic FNA105C2" "change block magic b'FNA105C2'"
edit clen0
run "a change block of length 0" "change block length 0, want 1 to 3672"
edit clen3673
run "a change block of length 3673" "change block length 3673, want 1 to 3672"
edit cafter
run "a byte after the change block text" "change block bytes after the text"
edit cline
run "a change block with a 41 byte line" "change block text is not"
sed -i '/^upt /d' "$o/build.txt"
run "a container absent from build.txt" "build.txt has no a105.upt line"
rm -f "$u"
run "no container" "a105.upt"
if [[ $(cat "$p/seq") == 0 && $tc == release ]]; then
    printf FNFWSIG1 > "$u.sig"
    run "a .sig beside a seq 0 class release container" "a105.upt.sig beside a class release seq 0 container"
elif [[ $(cat "$p/seq") == 0 ]]; then
    rm -f "${u:?}.sig"
    run "a seq 0 class $tc container with no .sig" "seq 0 class $tc with no a105.upt.sig"
fi
for c in "a105.files usr/bin/funeos" "a105.files usr/bin/funeos-fwsig" "a105.files usr/bin/funeos-abrefill" \
    "ramdisk.files usr/bin/funeos" "ramdisk-b.files usr/bin/funeos"; do
    set -- $c
    keyed "$1" "$2"
    run "seq 1000000 with a test key point in $1 $2" "$n/neg/${2##*/} carries the test key" FUNEOS_A105_SCRATCH="$n"
done
step=upt
for c in "a105.files usr/bin/funeos" "a105.files usr/bin/funeos-fwsig" "a105.files usr/bin/funeos-abrefill" \
    "ramdisk.files usr/bin/funeos" "ramdisk-b.files usr/bin/funeos"; do
    set -- $c
    if [[ $tc == release ]]; then
        keyed "$1" "$2" key 0
        run "seq 0 class release with a test key point in $1 $2" "$1: seq 0 class release with a test key in a binary" \
            FUNEOS_A105_SCRATCH="$n"
    elif [[ $2 == usr/bin/funeos ]]; then
        keyed "$1" "$2" none 0
        run "seq 0 class $tc with no test key in $1" "$1: seq 0 with a binary that does not trust the test key" \
            FUNEOS_A105_SCRATCH="$n"
    fi
done
step=verify
keyed ramdisk-b.files usr/bin/funeos stop
run "seq 1000000 with the update debug stops in ramdisk-b.files usr/bin/funeos" \
    "ramdisk-b.files: release seq 1000000 with the update debug stops in a binary" FUNEOS_A105_SCRATCH="$n"
if "$repo/build/a105/fw.sh" verify > /dev/null 2>&1; then
    echo "PASS upt-neg untouched"
    pass=$((pass + 1))
else
    echo "FAIL upt-neg untouched"
    fail=$((fail + 1))
fi
echo "uptneg: $pass passed, $fail failed"
((fail == 0))
