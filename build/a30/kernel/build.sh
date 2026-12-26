#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
me=build/a30/kernel/build.sh
kmod=$here/../kmod
b=${1:-}
case $b in
    a30) km=${FUNEOS_A30_KERNEL_OUT:-$repo-a30-kernel-out} ;;
    a50) km=${FUNEOS_A50_KERNEL_OUT:-$repo-a50-kernel-out} ;;
    *) b= ;;
esac
[[ $# == 2 && -n $b ]] || {
    echo "usage: $me a30|a50 PARTS (PARTS: the dir of Sony's update part 2.bin; build/a30/kmod/build.sh runs first)" >&2
    exit 2
}
out=${FUNEOS_A30_OWN_KERNEL_OUT:-$repo-a30-own-kernel-out}/$b
mkdir -p "$out"
exec 9> "$out/.lock"
flock -n 9 || { echo "$me: another build holds $out/.lock" >&2; exit 1; }
. "$kmod/get.sh"
rm -f "${out:?}/report.txt"
exec 8> "$km/.lock"
flock -s -n 8 || die "build/a30/kmod/build.sh runs in $km"

pins=$kmod/$(sed -n "s/^$b kpins //p" "$here/kernel.txt")
[[ -f $pins ]] || die "$here/kernel.txt names no pins file of build/a30/kmod for $b"
stamp="$(md5sum < "$pins" | cut -c1-32) $(md5sum < "$kmod/v2e.txt" | cut -c1-32)"
[[ $(cat "$km/stock/.src" 2> /dev/null) == "$stamp" ]] || die "$km/stock is not what ${pins##*/} pins, run build/a30/kmod/build.sh first"
[[ $(md5sum < "$km/stock/config" | cut -c1-32) == "$(awk '$1 == "config" {print $3}' "$pins")" ]] ||
    die "$km/stock/config is not the config ${pins##*/} pins"
[[ $(md5sum < "$2/2.bin" | cut -c1-32) == "$(awk '$1 == "bootimg" {print $3}' "$pins")" ]] ||
    die "$2/2.bin is not the bootimg ${pins##*/} pins"
python3 -I "$here/../mkboot.py" kernel "$2/2.bin" "$out/stock-zImage"

toolchain
gpl_source ""
container "$here" funeos-a30-kernel

build() {
    rm -rf "${out:?}/$1"
    mkdir -p "$out/$1"
    "${pm[@]}" run --rm --network none -v "$here:/a:ro" -v "$out/$1:/k" -v "$km/stock:/stock:ro" -v "$gpl:/gpl.tar.gz:ro" \
        -v "$tcd:/tc:ro" "$image" bash /a/build-in.sh "$b" "$1" "${FUNEOS_JOBS:-$(nproc)}" > "$out/$1.log" 2>&1 || {
        { grep -n -E '(^|[^_a-z])error:|undefined reference|No rule|\*\*\*' "$out/$1.log" || true; } | tail -n 20
        tail -n 20 "$out/$1.log"
        die "the $1 build of $b failed, log $out/$1.log"
    }
    grep '^kernel:' "$out/$1.log"
}

own=$({
    cat "$here/delta.txt"
    [[ ! -d $here/patches ]] || find "$here/patches" -type f -name '*.patch' -print0 | LC_ALL=C sort -z | xargs -0 -r cat
} | sha256sum | cut -c1-12)
[[ $(sed -n 's/^own changes //p' "$here/kernel.txt") == "$own" ]] ||
    die "the patches or delta.txt are not the ones kernel.txt's stamp stands for: give it a new 'own stamp' and 'own changes $own'"
key=$({
    cat "$here/build.sh" "$here/build-in.sh" "$here/part.py" "$here/Containerfile"
    grep "^$b " "$here/kernel.txt"
    echo "$gpl_sha $tc_sum $stamp"
    (cd "$km/stock" && sha256sum Image config kallsyms banner)
} | sha256sum | cut -c1-64)
if [[ $(cat "$out/sony/.equal" 2> /dev/null) != "$key" ]]; then
    build sony
fi
cmp "$out/sony/zImage" "$out/stock-zImage" || die "Sony's source does not build $b's shipped kernel, byte for byte"
echo "$key" > "$out/sony/.equal"
echo "$me: $b Sony's source builds the shipped kernel, $(stat -c %s "$out/stock-zImage") bytes equal"

build own
diff <(sort "$here/delta.txt") <({ diff "$out/sony/objs.txt" "$out/own/objs.txt" || true; } | sed -n 's/^[<>] [0-9a-f]* //p' | sort -u) ||
    die "$b: the objects that differ from Sony's are not the list in build/a30/kernel/delta.txt"
banner=$(strings -a "$out/own/Image" | grep '^Linux version 3' || true)
[[ $banner == "Linux version 3.10.26 (funeos@$b) "*" PREEMPT $(sed -n 's/^own stamp //p' "$here/kernel.txt")" ]] || die "$b: the kernel says '$banner'"
{
    echo "board $b"
    echo "gpl $gpl_sha"
    echo "toolchain arm-eabi-4.8 $tc_rev content $tc_sum"
    echo "tree $(cd "$here" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -c1-64)"
    echo "banner $banner"
    echo "zImage $(stat -c %s "$out/own/zImage") $(sha256sum < "$out/own/zImage" | cut -c1-64)"
    echo "objects $(wc -l < "$out/own/objs.txt"), $(wc -l < "$here/delta.txt") not Sony's"
} > "$out/report.txt"
cat "$out/report.txt"
