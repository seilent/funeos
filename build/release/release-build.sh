#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-build: $*" >&2
    exit 1
}
f=$repo/.funeos-release
[[ -f $f ]] || die "no $f, make the mirror with build/release/release-mirror.sh"
rev=$(awk '$1 == "rev" {print $2}' "$f")
version=$(awk '$1 == "version" {print $2}' "$f")
utc=$(awk '$1 == "utc" {print $2}' "$f")
[[ $rev =~ ^[0-9a-f]{40}$ && -n $version && $utc =~ ^[0-9]+$ ]] || die "bad $f"
[[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to this mirror's own cache"
stock=${FUNEOS_STOCK_WORK:?set FUNEOS_STOCK_WORK to the dir that holds tempotec-v1}
[[ -f $stock/tempotec-v1/v1.upt && -d $stock/hiby-r1 && -d $stock/r1 ]] ||
    die "no $stock/tempotec-v1/v1.upt, $stock/hiby-r1 or $stock/r1"
export FUNEOS_VERSION=$version FUNEOS_BUILD_UTC=$utc SOURCE_DATE_EPOCH=$utc FUNEOS_WORK=$repo/work
export FUNEOS_KERNEL_OUT=$repo-kernel-out TMPDIR=$repo-tmp FUNEOS_PODMAN_ROOT=$repo-podman
mkdir -p "$repo/work" "$TMPDIR"
ln -sfn "$stock/tempotec-v1" "$repo/work/tempotec-v1"
ln -sfn "$stock/hiby-r1" "$repo/work/hiby-r1"
ln -sfn "$stock/r1" "$repo/work/r1"
cd "$repo"
log=$repo/release-build.log
: > "$log"
step() {
    echo "release-build: $*" | tee -a "$log"
    "$@" >> "$log" 2>&1 || die "$* failed, log $log"
}
step kernel/fetch.sh
step player/bt/build.sh all
step player/mtp/build.sh all
step kernel/build.sh all
step env BOARD=v1 player/build.sh mips
step env BOARD=v1 player/build.sh host
step build/v1/fw.sh all
step env BOARD=r1 player/build.sh mips
step env BOARD=r1 player/build.sh host
step build/r1/fw.sh all
step player/dev/mapkeep.sh --class image player/out/v1/mips
step player/dev/mapkeep.sh --class image player/out/r1/mips
sha256sum "$repo/work/out/v1.upt" | tee "$repo/v1.upt.sha256"
sha256sum "$repo/work/out/r1.upt" | tee "$repo/r1.upt.sha256"
echo "release-build: $version rev $rev, $repo/work/out/v1.upt and r1.upt"
