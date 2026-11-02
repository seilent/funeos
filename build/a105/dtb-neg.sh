#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
img=$work/out/a105/dtbo-004.img
dtb=$work/a105-fw/dtb-004
row=$repo/build/a105/dtbo-004.txt
[[ -f $img && -d $dtb ]] || { echo "a105-dtb-neg: no $img or $dtb, run build/a105/fw.sh all" >&2; exit 2; }
avb=$("$repo/build/a105/avb/tools.sh") || exit 2
read -r dn dp dv < "$row"
k=$(mktemp -d) || exit 2
trap 'rm -rf "${k:?}"' EXIT
cp "$img" "$k/img" && cp "$row" "$k/row" || exit 2
pass=0 fail=0

restore() {
    cp "$k/img" "$img" && cp "$k/row" "$row"
}
trap 'restore && rm -rf "${k:?}" || echo "a105-dtb-neg: restore failed, copies in $k" >&2' EXIT

run() {
    local what=$1 want=$2 out rc=0
    out=$("$repo/build/a105/fw.sh" verify 2>&1) || rc=$?
    if ((rc != 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $what"
        pass=$((pass + 1))
    else
        echo "FAIL $what"
        tail -3 <<< "$out"
        fail=$((fail + 1))
    fi
    restore
}

entry() {
    local i=$1 j a=()
    for j in 0 1 2 3 4 5; do
        cp "$dtb/sony-imx8mm-icx1293-$j.dtb" "$k/$j.dtb" || return 1
        a+=("$k/$j.dtb" "--id=$j")
    done
    fdtput -d "$k/$i.dtb" "$dn" "$dp" && python3 "$avb/mkdtboimg.py" create "$img" --page_size=2048 "${a[@]}" > /dev/null
}

malformed="is not one node, property, value row"
printf '%s %s %s\n' "$dn" "$dp" "$dv" "$dn" "$dp" "$dv" > "$row"
run "a second row" "$malformed"
printf '%s %s %s\n' "${dn#/}" "$dp" "$dv" > "$row"
run "a node path without a leading slash" "$malformed"
printf '%s %s x%s\n' "$dn" "$dp" "$dv" > "$row"
run "a value that is not a number" "$malformed"
printf '%s %s\n' "$dn" "$dp" > "$row"
run "no value" "$malformed"
for i in 0 5; do
    if entry "$i"; then
        run "entry $i without $dp" "dtbo-004.img entry $i has no $dp $dv on $dn"
    else
        echo "FAIL entry $i without $dp: no image"
        fail=$((fail + 1))
        restore
    fi
done
if "$repo/build/a105/fw.sh" verify > /dev/null 2>&1; then
    echo "PASS untouched"
    pass=$((pass + 1))
else
    echo "FAIL untouched"
    fail=$((fail + 1))
fi
echo "dtbneg: $pass passed, $fail failed"
((fail == 0))
