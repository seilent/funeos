#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
o=$work/out/a105
b=$o/slot-b/boot_b.img
[[ -f $b ]] || { echo "a105-bootb-neg: no $b, run build/a105/fw.sh all" >&2; exit 2; }
cp "$b" "$b.keep"
pass=0 fail=0

restore() {
    cp "$b.keep" "$b"
    (cd "$o/slot-b" && md5sum boot_b.img > md5.txt)
}

case_() {
    local what=$1 off=$2 want=$3 out rc=0
    cp "$b.keep" "$b"
    printf '\x5a' | dd of="$b" bs=1 seek="$off" conv=notrunc 2> /dev/null
    (cd "$o/slot-b" && md5sum boot_b.img > md5.txt)
    out=$("$repo/build/a105/fw.sh" verify 2>&1) || rc=$?
    if ((rc != 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $what"
        pass=$((pass + 1))
    else
        echo "FAIL $what"
        grep -m2 -E "Error|failed" <<< "$out"
        fail=$((fail + 1))
    fi
}

case_ "a cmdline byte" 64 "header differs from the source"
case_ "a kernel byte" 4096 "kernel bytes differ"
case_ "a byte after the old sections" 41811970 "the AVB footer"
case_ "second_addr" 30 "header differs from the source"
restore
rm -f "$b.keep"
if "$repo/build/a105/fw.sh" verify > /dev/null 2>&1; then
    echo "PASS untouched"
    pass=$((pass + 1))
else
    echo "FAIL untouched"
    fail=$((fail + 1))
fi
echo "bneg: $pass passed, $fail failed"
((fail == 0))
