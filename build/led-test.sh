#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
script=$repo/overlay-v1/module_driver/leds_sgm31324_add.sh
bbdir=$(BOARD=v1 "$repo/build/busybox.sh") || exit 1
root=$(mktemp -d "${TMPDIR:-/tmp}/led-test.XXXXXX")
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/stub" "$root/module_driver" "$root/sys/module/leds_sgm31324_add/parameters"
printf '#!/bin/sh\necho "insmod $*" >> "$FUNEOS_ROOT/calls"\n' > "$root/stub/insmod"
chmod 755 "$root/stub/insmod"
sed 's/> sgm31324$/>> sgm31324/' "$script" > "$root/run.sh"
(cd "$root/module_driver" && env -i HOME=/ FUNEOS_ROOT="$root" PATH="$root/stub:$bbdir" "$bbdir/busybox" sh "$root/run.sh")
rc=$?
fails=()
[[ $rc == 0 ]] || fails+=("exit $rc")
[[ $(cat "$root/calls") == "insmod $root/module_driver/leds_sgm31324_add.ko" ]] || fails+=("insmod")
stock=(00000000540001010706 000000004500380B0000 00000000540000060600 00000000450040040000 00000000000000000006
    001E7D0042BB2F000006 000E7D0042663F000006 00000000440000050006 00000000540000000D06 0000000051001C000506)
scale() {
    python3 -c 'import sys; b = bytearray.fromhex(sys.argv[1]); k = int(sys.argv[2])
for i in (6, 7, 8): b[i] = max(0, round((b[i] + 1) / k) - 1)
print(b.hex().upper())' "$1" "$2"
}
want=(i2c_bus_num=0 enable_gpio=-1 enable_active_level=-1 wled_gpio=PC01 wled_active_level=1 wled_pattern_id=31 alloc=31)
for k in 1 2 4; do
    for r in "${stock[@]}"; do
        if [[ $k == 1 ]]; then want+=("regs=$r"); else want+=("regs=$(scale "$r" "$k")"); fi
    done
done
want+=(regs=00000000000000000006 register)
mapfile -t got < "$root/sys/module/leds_sgm31324_add/parameters/sgm31324"
[[ ${#got[@]} == "${#want[@]}" ]] || fails+=("${#got[@]} writes, want ${#want[@]}")
for i in "${!want[@]}"; do
    [[ ${got[$i]:-} == "${want[$i]}" ]] || fails+=("write $i '${got[$i]:-}', want '${want[$i]}'")
done
if ((${#fails[@]})); then
    printf 'led-test: FAIL %s\n' "${fails[@]}"
    exit 1
fi
echo "led-test: ${#want[@]} writes in order, passed"
