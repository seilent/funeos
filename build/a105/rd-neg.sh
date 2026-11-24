#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
s=$work/a105-fw
n=$work/a105-fw-neg
k=${FUNEOS_A105_KERNEL:-$repo/$(awk '$1 == "dir" {print $2}' "$repo/kernel/boards/a105/kernel.txt")}
kn=$work/a105-kernel-neg
[[ -f $s/ramdisk.files ]] || { echo "a105-rd-neg: no $s/ramdisk.files, run build/a105/fw.sh all" >&2; exit 2; }
[[ -f $k/config ]] || { echo "a105-rd-neg: no $k/config" >&2; exit 2; }
pass=0 fail=0

run() {
    local what=$1 want=$2 out rc=0
    out=$(FUNEOS_A105_SCRATCH=$n "$repo/build/a105/fw.sh" verify 2>&1) || rc=$?
    if ((rc != 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $what: $(grep -m1 -E 'AssertionError|Error' <<< "$out")"
        pass=$((pass + 1))
    else
        echo "FAIL $what"
        tail -3 <<< "$out"
        fail=$((fail + 1))
    fi
}

fresh() {
    rm -rf "${n:?}"
    cp -a "$s" "$n"
}

fresh
sed -i 's|^\./init f 755 |./init f 644 |' "$n/ramdisk.files"
run "init mode in the manifest differs from the image" "init: mode 100755, built f 644"
fresh
echo "./etc/extra f 644 build /dev/null" >> "$n/ramdisk.files"
run "an entry built but not in the image" "entries differ: ['etc/extra']"
fresh
sed -i 's|^\(\./usr/bin/funeos f 755 player \).*|\1/bin/true|' "$n/ramdisk.files"
run "funeos content differs from its source" "usr/bin/funeos: content differs from /bin/true"
fresh
sed -i 's|^\./bin/sh l 777 link .*|./bin/sh l 777 link ../bin/true|' "$n/ramdisk.files"
run "a link target differs" "bin/sh: link to ../bin/busybox, built ../bin/true"
fresh
po=$work/a105-player-neg
rm -rf "${po:?}"
mkdir -p "$po"
cp -rs "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105" "$po/a105"
f=release
[[ $(cat "$po/a105/trust") != release ]] || f=fwtest
rm -f "$po/a105/trust"
echo "$f" > "$po/a105/trust"
FUNEOS_PLAYER_OUT=$po run "a flipped trust class in the player out: its funeos no longer matches it" "trust says $f"
rm -rf "${po:?}"
fresh
mkdir -p "$po"
cp -rs "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105" "$po/a105"
rm -f "$po/a105/a64/funeos"
cp "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105/a64/funeos" "$po/a105/a64/funeos"
printf '\0FUNEOS_WEB_HOOKS 1\0' >> "$po/a105/a64/funeos"
FUNEOS_PLAYER_OUT=$po run "a player out funeos with the web dev hooks" "$po/a105/a64/funeos carries the web dev hooks"
rm -rf "${po:?}"
fresh
mkdir -p "$po"
cp -rs "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105" "$po/a105"
rm -f "$po/a105/a64/funeos-fatck"
cp "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105/a64/funeos-fatck" "$po/a105/a64/funeos-fatck"
printf '\0FUNEOS_FATCK_SIZE 1\0' >> "$po/a105/a64/funeos-fatck"
FUNEOS_PLAYER_OUT=$po run "a player out funeos-fatck with the fatck size seam" \
    "$po/a105/a64/funeos-fatck carries the fatck test size seam"
rm -rf "${po:?}"
rm -rf "${kn:?}"
mkdir -p "$kn"
sed '/^CONFIG_EXFAT_FS=y$/d' "$k/config" > "$kn/config"
FUNEOS_A105_KERNEL=$kn run "a kernel config without exfat" "needs CONFIG_EXFAT_FS=y, $kn/config does not have it"
for m in DEVTMPFS DEVTMPFS_MOUNT; do
    sed "/^CONFIG_$m=y\$/d" "$k/config" > "$kn/config"
    FUNEOS_A105_KERNEL=$kn run "a kernel config without CONFIG_$m=y" "needs CONFIG_$m=y, $kn/config does not have it"
done
rm -rf "${n:?}" "${kn:?}"
if "$repo/build/a105/fw.sh" verify > /dev/null 2>&1; then
    echo "PASS untouched: verify ok"
    pass=$((pass + 1))
else
    echo "FAIL untouched"
    fail=$((fail + 1))
fi
echo "rdneg: $pass passed, $fail failed"
((fail == 0))
