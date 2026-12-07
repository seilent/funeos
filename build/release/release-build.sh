#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-build: $*" >&2
    exit 1
}
. "$repo/build/sign/kinds.sh"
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
ledger=$HOME/keystores/ledger/signed.txt siteconf=$HOME/.config/funeos/site.conf kept=
export FUNEOS_VERSION=$version FUNEOS_BUILD_UTC=$utc SOURCE_DATE_EPOCH=$utc FUNEOS_WORK=$repo/work
export FUNEOS_KERNEL_OUT=$repo-kernel-out TMPDIR=$repo-tmp FUNEOS_PODMAN_ROOT=$repo-podman
mkdir -p "$repo/work" "$TMPDIR"
. "$repo/player/dev/boards.sh"
boards=() kinds=() upts=() paths=() kern=0
declare -A prevs=() files=()
for b in $(board_names); do
    board_facts "$b" || die "player/board/boards.txt row $b"
    pl=
    if [[ $board_image != - && -f $repo/$board_image/image.conf ]]; then
        pl=$(awk '$1 == "prev" {$1 = ""; print substr($0, 2)}' "$repo/$board_image/image.conf")
        [[ -z $pl || $pl =~ ^[A-Z][A-Z0-9_]*\ [A-Z][A-Z0-9_]*$ ]] ||
            die "$board_image/image.conf has a prev line other than one FIRSTVAR PREVVAR"
        for p in $pl; do
            [[ -z ${!p:-} ]] ||
                die "$p is set: release-build.sh sets $b's prev inputs from the signing ledger and the kept set"
        done
    fi
    if [[ -n $want ]]; then
        [[ $b == "$want" ]] || continue
        [[ $board_image != - && $board_legs != halted ]] || die "$f names $b, a board with no image or halted"
    elif [[ $board_image == - || $board_legs == halted ]]; then
        continue
    fi
    "$repo/build/lib/facts.sh" "$b" || die "build/lib/facts.sh $b failed"
    kind_file "$repo" "$b" || die "build/lib/trait.sh reads no release file of $b"
    [[ -n $kf_name ]] || die "$b has no release file, no kSignFile or kUpdateFile"
    conf=$repo/$board_image/image.conf
    sl=$(awk '$1 == "stock" {$1 = ""; print substr($0, 2)}' "$conf")
    [[ -n $sl && $sl != *$'\n'* ]] || die "$conf has no one stock line"
    read -r -a sd <<< "$sl"
    paths+=("${sd[@]}")
    ! awk '$1 == "kernel" {f = 1} END {exit !f}' "$conf" || kern=1
    boards+=("$b") kinds+=("$kf_kind")
    upts+=("$kf_name")
    prevs[$b]=$pl files[$b]=$kf_name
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
prev_inputs() {
    local b=$1 fv=$2 pp=$3 l v s sig f w rc=0
    [[ -f $ledger ]] || die "no signing ledger $ledger, $b's prev inputs come from it"
    l=$(awk -v b="$b" -v v="$version" '$2 == b && $1 != v' "$ledger" | tail -n 1)
    if [[ -z $l ]]; then
        pv=$fv=$version
        echo "release-build: $b has no line before $version in $ledger: $pv, its first release" | tee -a "$log"
        return 0
    fi
    read -r v _ s _ sig _ <<< "$l"
    [[ $v =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ && $s =~ ^[0-9]+$ && $sig =~ ^[0-9a-f]{64}$ ]] ||
        die "$ledger: bad $b line $l"
    [[ -n $kept ]] || kept=$(awk '$1 == "kept" && NF == 2 {print $2}' "$siteconf" 2> /dev/null)
    [[ $kept =~ ^/[A-Za-z0-9._/-]+$ ]] || die "no kept line in $siteconf, $b's previous release file is in the kept set"
    f=$kept/fw/$v/pub/${files[$b]}
    [[ -f $f && -f $f.sig ]] || die "no $f and $f.sig, the kept copy of $b's newest signed version $v"
    [[ $(sha256sum < "$f.sig" | cut -c1-64) == "$sig" ]] || die "$f.sig is not the SIGSHA of $v $b in $ledger"
    w=$repo/$board_outdir/host/funeos-fwsig
    "$w" "$f" "$f.sig" "$s" > /dev/null || rc=$?
    ((rc == 0)) || die "$w refuses $f at seq $s, rc $rc"
    pv=$pp=$f
    echo "release-build: $b $pv, $v seq $s" | tee -a "$log"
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
        A105Ab | Sidecar)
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
    if ((!player)) && [[ -n ${prevs[$b]} ]]; then
        prev_inputs "$b" ${prevs[$b]}
        step env "$pv" "$board_image/fw.sh" all
    elif ((!player)); then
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
