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
    r1 | v1 | spin | wdt | hib) target=$1 ;;
    *) echo "usage: boot/spl/build.sh r1 | v1 | spin | wdt | hib" >&2; exit 2 ;;
esac

[[ -f $tar ]] || die "no SDK tarball $tar, run kernel/fetch.sh"
mkdir -p "$out"
exec 9> "$out/.lock"
flock -n 9 || die "another build holds $out/.lock"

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
if ! "${pm[@]}" run --rm --memory=4g --cpus="$jobs" -e SOURCE_DATE_EPOCH="$epoch" -v "$here:/spl:ro" -v "$out:/out" \
    -v "$tar:/sdk.tar.bz2:ro" "$image" bash /spl/build-in.sh "$target" "$jobs" > "$log" 2>&1; then
    tail -n 30 "$log"
    die "build failed, log $log"
fi
bin=$out/$target/out.bin
size=$(stat -c %s "$bin")
(( size <= max )) || die "$target is $size bytes, $(( size - max )) over $max"
cp "$bin" "$out/$target/spl.bin"
md5sum < "$bin" | cut -c1-32 > "$out/$target/spl.md5"
echo "boot/spl/build.sh: $target $size bytes, $(( max - size )) left, md5 $(cat "$out/$target/spl.md5")"
