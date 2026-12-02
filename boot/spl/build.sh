#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_SPL_OUT:-$repo/out/spl}
tar=$cache/ingenic/ingenic-linux-kernel4.4.94-x1600-v6.0-20240606.tar.bz2
sha=3e8c101b7c12667dcfed888e2eda63cfa833c6e20f22569e2b646c40f8523641
max=20480

die() {
    echo "boot/spl/build.sh: $*" >&2
    exit 1
}

case ${1:-} in
    r1 | v1 | spin | wdt | hib | mtd0w) target=$1 ;;
    repair) target=repair ;;
    *) echo "usage: boot/spl/build.sh r1 | v1 | spin | wdt | hib | mtd0w | repair <unit record> <dump>" >&2; exit 2 ;;
esac

mkdir -p "$out"
out=$(cd "$out" && pwd)
exec 9> "$out/.lock"
flock -n 9 || die "another build holds $out/.lock"

if [[ $target == mtd0w ]]; then
    obj=$repo/player/objects.sh
    tcn=mips32el--musl--stable-2026.08-1
    tch=mipsel-linux
    grep -q "mips) tc_name=$tcn tc_host=$tch " "$obj" || die "player/objects.sh mips toolchain changed, update boot/spl/build.sh"
    cc=$cache/$tcn/bin/$tch-gcc
    [[ -x $cc ]] || die "no $cc, run player/build.sh v1 first to fetch the mips toolchain"
    "$cc" -std=gnu23 -O2 -Wall -static -march=mips32r2 -o "$out/mtd0w" "$here/mtd0w.c" || die "mtd0w compile failed"
    grep -q -a funeos-mtd0-writer "$out/mtd0w" || die "built mtd0w lacks the funeos-mtd0-writer marker"
    grep -q -F funeos-mtd0-writer "$here/mtd0.sh" || die "boot/spl/mtd0.sh lacks the funeos-mtd0-writer marker"
    md5sum < "$out/mtd0w" | cut -c1-32 > "$out/mtd0w.md5"
    echo "boot/spl/build.sh: mtd0w $(stat -c %s "$out/mtd0w") bytes, md5 $(cat "$out/mtd0w.md5")"
    exit 0
fi

rec=
dump=
if [[ $target == repair ]]; then
    rec=${2:-} dump=${3:-}
    [[ -f $rec ]] || die "no unit record $rec, usage: boot/spl/build.sh repair <unit record> <dump>"
    [[ -f $dump ]] || die "no dump $dump"
    rec=$(readlink -f "$rec") dump=$(readlink -f "$dump")
    board=$(sed -n 's/^board //p' "$rec" | head -1)
    [[ $board == r1 || $board == v1 ]] || die "unit record board '${board:-}' is not r1 or v1"
    target=repair-$board
fi

[[ -f $tar ]] || die "no SDK tarball $tar, run kernel/fetch.sh"

id=$(stat -c '%s %Y' "$tar")
if [[ $(cat "$out/.sdk" 2> /dev/null) != "$id $sha" ]]; then
    echo "$sha  $tar" | sha256sum -c --status || die "sha256 mismatch for $tar"
    echo "$id $sha" > "$out/.sdk"
fi

epoch=${SOURCE_DATE_EPOCH:-$(git -C "$repo" log -1 --format=%ct -- boot/spl 2> /dev/null || true)}
[[ $epoch =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH ${epoch:-unset} and no commit of boot/spl, want seconds"

image=funeos-kernel:$(sha256sum < "$repo/kernel/Containerfile" | cut -c1-12)
pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
if ! "${pm[@]}" image exists "$image" 2> /dev/null; then
    "${pm[@]}" build -q -t "$image" -f "$repo/kernel/Containerfile" "$repo/kernel" > "$out/image.log" 2>&1 ||
        { tail -n 30 "$out/image.log"; die "podman build failed, log $out/image.log"; }
fi

jobs=$(nproc)
(( jobs < 4 )) || jobs=4
log=$out/$target.log
runopt=(--rm --memory=4g --cpus="$jobs" -e SOURCE_DATE_EPOCH="$epoch" -v "$here:/spl:ro" -v "$out:/out" -v "$tar:/sdk.tar.bz2:ro")
if [[ $target == repair-* ]]; then
    runopt+=(-v "$rec:/rec:ro" -v "$dump:/dump:ro" -e REPAIR_REC=/rec -e REPAIR_DUMP=/dump)
fi
if ! "${pm[@]}" run "${runopt[@]}" "$image" bash /spl/build-in.sh "$target" "$jobs" > "$log" 2>&1; then
    tail -n 30 "$log"
    die "build failed, log $log"
fi
bin=$out/$target/out.bin
size=$(stat -c %s "$bin")
(( size <= max )) || die "$target is $size bytes, $(( size - max )) over $max"
cp "$bin" "$out/$target/spl.bin"
md5sum < "$bin" | cut -c1-32 > "$out/$target/spl.md5"
echo "boot/spl/build.sh: $target $size bytes, $(( max - size )) left, md5 $(cat "$out/$target/spl.md5")"
