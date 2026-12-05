#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-build: $*" >&2
    exit 1
}
player=0
if [[ ${1:-} == --player ]]; then
    player=1
    shift
fi
(($# == 0)) || { echo "usage: release-build.sh [--player]" >&2; exit 2; }
f=$repo/.funeos-release
[[ -f $f ]] || die "no $f, make the mirror with build/release/release-mirror.sh"
rev=$(awk '$1 == "rev" {print $2}' "$f")
version=$(awk '$1 == "version" {print $2}' "$f")
utc=$(awk '$1 == "utc" {print $2}' "$f")
[[ $rev =~ ^[0-9a-f]{40}$ && -n $version && $utc =~ ^[0-9]+$ ]] || die "bad $f"
[[ ! $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ || $("$repo/build/sign/fwseq.sh" "$version") != 0 ]] ||
    die "the mirror's version $version is a release version fwseq.sh refuses (seq 0)"
want=$(awk '$1 == "board" {$1 = ""; print substr($0, 2)}' "$f")
[[ $want =~ ^([a-z0-9]+)?$ ]] || die "$f has a board line other than one board name"
[[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to this mirror's own cache"
"$repo/player/dev/mapkeep.sh" --store > /dev/null || die "no map store"
[[ -z ${FUNEOS_R1_CODEC:-} ]] || die "FUNEOS_R1_CODEC '$FUNEOS_R1_CODEC' is for dev images only"
[[ -z ${FUNEOS_V1_CODEC:-} ]] || die "FUNEOS_V1_CODEC '$FUNEOS_V1_CODEC' is for dev images only"
stock=${FUNEOS_STOCK_WORK:?set FUNEOS_STOCK_WORK to the dir that holds the stock paths the recipes name}
export FUNEOS_VERSION=$version FUNEOS_BUILD_UTC=$utc SOURCE_DATE_EPOCH=$utc FUNEOS_WORK=$repo/work
export FUNEOS_KERNEL_OUT=$repo-kernel-out TMPDIR=$repo-tmp FUNEOS_PODMAN_ROOT=$repo-podman
mkdir -p "$repo/work" "$TMPDIR"
. "$repo/player/dev/boards.sh"
boards=() kinds=() upts=() paths=() kern=0
for b in $(board_names); do
    board_facts "$b" || die "player/board/boards.txt row $b"
    if [[ -n $want ]]; then
        [[ $b == "$want" ]] || continue
        [[ $board_image != - && $board_legs != halted ]] || die "$f names $b, a board with no image or halted"
    elif [[ $board_image == - || $board_legs == halted ]]; then
        continue
    fi
    "$repo/build/lib/facts.sh" "$b" || die "build/lib/facts.sh $b failed"
    kind=$("$repo/build/lib/trait.sh" "$b" kUpdateKind)
    case $kind in
        V1Ota | A105Ab) ;;
        *) die "$b updates by $kind, release-build builds V1Ota and A105Ab" ;;
    esac
    conf=$repo/$board_image/image.conf
    sl=$(awk '$1 == "stock" {$1 = ""; print substr($0, 2)}' "$conf")
    [[ -n $sl && $sl != *$'\n'* ]] || die "$conf has no one stock line"
    read -r -a sd <<< "$sl"
    paths+=("${sd[@]}")
    ! awk '$1 == "kernel" {f = 1} END {exit !f}' "$conf" || kern=1
    boards+=("$b") kinds+=("$kind")
    upts+=("$("$repo/build/lib/trait.sh" "$b" kUpdateFile)")
done
[[ -z $want || ${boards[0]:-} == "$want" ]] || die "$f names $want, no row of player/board/boards.txt"
((${#boards[@]})) || die "no release board in player/board/boards.txt"
for p in $(printf '%s\n' "${paths[@]}" | LC_ALL=C sort -u); do
    [[ $p =~ ^[a-z0-9][a-z0-9._-]*(/[A-Za-z0-9][A-Za-z0-9._-]*)*$ && -e $stock/$p ]] ||
        die "no $stock/$p, a stock path of the recipes"
done
for d in $(printf '%s\n' "${paths[@]%%/*}" | LC_ALL=C sort -u); do
    ln -sfn "$stock/$d" "$repo/work/$d"
done
cd "$repo"
log=$repo/release-build.log
: > "$log"
step() {
    echo "release-build: $*" | tee -a "$log"
    "$@" >> "$log" 2>&1 || die "$* failed, log $log"
}
((player || !kern)) || step kernel/fetch.sh
v1ota=0
for i in "${!boards[@]}"; do
    board_facts "${boards[i]}"
    case ${kinds[i]} in
        V1Ota)
            ((v1ota)) || {
                step player/bt/build.sh all
                step player/mtp/build.sh all
            }
            v1ota=1
            ;;
        A105Ab)
            step env BOARD="${boards[i]}" player/bt/build.sh all
            step env BOARD="${boards[i]}" player/mtp/build.sh "$board_arch"
            ((player)) || step build/pkg/adbd/build.sh
            ;;
    esac
done
((player || !kern)) || step kernel/build.sh all
for b in "${boards[@]}"; do
    board_facts "$b"
    step env BOARD="$b" player/build.sh "$board_arch"
    step env BOARD="$b" player/build.sh host
    if ((!player)); then
        step "$board_image/fw.sh" all
    elif [[ $(awk '$1 == "base" {print $4}' "$board_image/image.conf") == scratch ]]; then
        step "$board_image/fw.sh" unpack
    fi
done
elfs=()
for b in "${boards[@]}"; do
    board_facts "$b"
    step player/dev/mapkeep.sh --class image "$board_outdir/$board_arch"
    elfs+=("$repo/$board_outdir/$board_arch/funeos")
done
if ((player)); then
    echo "release-build: $version rev $rev, players ${elfs[*]}"
    exit 0
fi
for u in "${upts[@]}"; do
    sha256sum "$repo/work/out/$u" | tee "$repo/$u.sha256"
done
grep -E '^fw-[a-z0-9]+: warn: ' "$log" | LC_ALL=C sort -u | sed 's/^/release-build: /' || true
echo "release-build: $version rev $rev, ${upts[*]/#/$repo/work/out/}"
