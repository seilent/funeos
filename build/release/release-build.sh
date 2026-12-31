#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-build: $*" >&2
    exit 1
}
. "$repo/build/sign/kinds.sh"
. "$repo/build/lib/identity.sh"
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
[[ $want =~ ^([a-z0-9]+( [a-z0-9]+)*)?$ ]] || die "$f has a board line other than board names"
[[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to this mirror's own cache"
"$repo/player/dev/mapkeep.sh" --store > /dev/null || die "no map store"
[[ -z ${FUNEOS_R1_CODEC:-} ]] || die "FUNEOS_R1_CODEC '$FUNEOS_R1_CODEC' is for dev images only"
[[ -z ${FUNEOS_V1_CODEC:-} ]] || die "FUNEOS_V1_CODEC '$FUNEOS_V1_CODEC' is for dev images only"
[[ -z ${FUNEOS_AP80_KERNEL:-} ]] || die "FUNEOS_AP80_KERNEL '$FUNEOS_AP80_KERNEL' is for dev images only"
[[ -z ${FUNEOS_ADBD_OUT:-} ]] || die "FUNEOS_ADBD_OUT '$FUNEOS_ADBD_OUT' is for dev images only"
[[ -z ${FUNEOS_MTP_OUT:-} ]] || die "FUNEOS_MTP_OUT '$FUNEOS_MTP_OUT' is for dev images only"
[[ -z ${FUNEOS_BUSYBOX_STOCK:-} ]] || die "FUNEOS_BUSYBOX_STOCK '$FUNEOS_BUSYBOX_STOCK' is for dev images only"
[[ ${FUNEOS_A30_DEVROOT:-0} == 0 ]] || die "FUNEOS_A30_DEVROOT '$FUNEOS_A30_DEVROOT' builds a dev root image, not a release"
[[ ${FUNEOS_A30_PACKED:-0} == 0 ]] || die "FUNEOS_A30_PACKED '$FUNEOS_A30_PACKED' builds a packed a30.upg, a40.upg or a50.upg, which v0.6.2.2 and older refuse"
[[ ${FUNEOS_R4_DEVROOT:-0} == 0 ]] || die "FUNEOS_R4_DEVROOT '$FUNEOS_R4_DEVROOT' builds a dev root image, not a release"
[[ -z ${FUNEOS_SIG_TESTKEY:-} ]] || die "FUNEOS_SIG_TESTKEY '$FUNEOS_SIG_TESTKEY' is for test builds only"
[[ ${FUNEOS_DEVCTL:-0} == 0 ]] || die "FUNEOS_DEVCTL '$FUNEOS_DEVCTL' builds the dev control, not a release"
[[ ${FUNEOS_SYNC:-0} == 0 ]] || die "FUNEOS_SYNC '$FUNEOS_SYNC' builds device sync in, not a release"
[[ -z ${FUNEOS_LASTFM_PROPS:-} ]] || die "FUNEOS_LASTFM_PROPS is for dev builds only"
. "$repo/build/lib/lfmkeys.sh"
export FUNEOS_LASTFM_NEED=1
lfm_load || die "no Last.fm pair to embed: $(lfm_path)"
lfm_wipe
unset FUNEOS_PLAYER_OUT
stock=${FUNEOS_STOCK_WORK:?set FUNEOS_STOCK_WORK to the dir that holds the stock paths the recipes name}
ledger=$HOME/keystores/ledger/signed.txt siteconf=$HOME/.config/funeos/site.conf kept=
export FUNEOS_VERSION=$version FUNEOS_DEVCTL=0 FUNEOS_SYNC=0 FUNEOS_BUILD_UTC=$utc SOURCE_DATE_EPOCH=$utc
export FUNEOS_WORK=$repo/work FUNEOS_KERNEL_OUT=$repo-kernel-out TMPDIR=$repo-tmp FUNEOS_PODMAN_ROOT=$repo-podman
mkdir -p "$repo/work" "$TMPDIR"
. "$repo/player/dev/boards.sh"
boards=() kinds=() upts=() paths=() kern=0 kbuilds=()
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
        [[ " $want " == *" $b "* ]] || continue
        [[ $board_image != - && $board_legs != halted ]] || die "$f names $b, a board with no image or halted"
    elif [[ $board_image == - || $board_legs == halted ]]; then
        continue
    fi
    "$repo/build/lib/facts.sh" "$b" || die "build/lib/facts.sh $b failed"
    kind_file "$repo" "$b" || die "build/lib/trait.sh reads no release file of $b"
    [[ -n $kf_name ]] || die "$b has no release file, no kSignFile or kUpdateFile"
    conf=$repo/$board_image/image.conf
    if [[ -f $conf ]]; then
        sl=$(awk '$1 == "stock" {$1 = ""; print substr($0, 2)}' "$conf")
        [[ -n $sl && $sl != *$'\n'* ]] || die "$conf has no one stock line"
        read -r -a sd <<< "$sl"
        paths+=("${sd[@]}")
        ! awk '$1 == "kernel" {f = 1} END {exit !f}' "$conf" || kern=1
        kl=$(awk '$1 == "kbuild" {$1 = ""; print substr($0, 2)}' "$conf")
        [[ $kl =~ ^([a-z0-9]+)?$ ]] || die "$conf has a kbuild line other than one kernel/build.sh level"
        [[ -z $kl ]] || kbuilds+=("$kl")
    fi
    boards+=("$b") kinds+=("$kf_kind")
    upts+=("$kf_name")
    prevs[$b]=$pl files[$b]=$kf_name
done
[[ -z $want || "${boards[*]}" == "$want" ]] || die "$f names $want, the rows of player/board/boards.txt give ${boards[*]}"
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
pb=0 pbs=" "
for b in "${boards[@]}"; do
    [[ -z ${prevs[$b]} ]] || pb=1 pbs+="$b "
done
vs=$("$repo/build/sign/fwseq.sh" "$version")
if ((player || !pb)); then
    [[ -z ${FUNEOS_RELEASE_PREV_TAG:-} && -z ${FUNEOS_RELEASE_PREV_DIR:-} ]] ||
        echo "release-build: FUNEOS_RELEASE_PREV_TAG and FUNEOS_RELEASE_PREV_DIR are not used, this build takes no" \
            "prev input" | tee -a "$log"
elif [[ -z ${FUNEOS_RELEASE_PREV_TAG:-} && $vs != 0 && -f $ledger ]]; then
    rc=0
    awk -v s="$vs" -v p="$pbs" '$3 + 0 < s + 0 && index(p, " " $2 " ") {f = 1} END {exit !f}' "$ledger" || rc=$?
    ((rc <= 1)) || die "cannot read $ledger"
    if ((rc == 0)); then
        [[ -n ${FUNEOS_SIGN_GIT:-} ]] && kind_git "$FUNEOS_SIGN_GIT" rev-parse --git-dir > /dev/null 2>&1 ||
            die "set FUNEOS_SIGN_GIT to the funeOS checkout: the prev picks of${pbs% } read its tags and" \
                "refs/board refs"
        kind_tags
    fi
fi
((player || (!kern && !${#kbuilds[@]}))) || step kernel/fetch.sh
for b in "${boards[@]}"; do
    board_facts "$b"
    [[ -f $board_image/image.conf ]] || continue
    ul=$(awk '$1 == "unpack" {$1 = ""; print substr($0, 2)}' "$board_image/image.conf")
    [[ -n $ul ]] || continue
    [[ $ul =~ ^([a-z0-9][a-z0-9._/-]*)\ ([0-9a-f]{64})$ && " ${paths[*]} " == *" ${BASH_REMATCH[1]} "* ]] ||
        die "$board_image/image.conf has an unpack line other than one PATH SHA256 of its stock line"
    uf=$repo/work/${BASH_REMATCH[1]} us=${BASH_REMATCH[2]}
    [[ $(sha256sum < "$uf" | cut -c1-64) == "$us" ]] || die "$uf is not the stock file $us of $board_image/image.conf"
    step env BOARD="$b" "$board_image/fw.sh" unpack "$uf"
    [[ $(sha256sum < "$repo/work/${uf##*/}" | cut -c1-64) == "$us" ]] || die "work/${uf##*/}, the file unpacked, is not $us"
done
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
            wo=" $([[ ! -f $board_image/image.conf ]] || awk '$1 == "without" {$1 = ""; print substr($0, 2)}' "$board_image/image.conf") "
            [[ $wo == *" mtp "* ]] || step env BOARD="${boards[i]}" player/mtp/build.sh "$board_arch"
            [[ $wo == *" adbd "* ]] || step env BOARD="${boards[i]}" build/pkg/adbd/build.sh
            ;;
    esac
done
((player || !kern)) || step kernel/build.sh all
((player || !kern)) || step player/dev/mapkeep.sh --kernel "$FUNEOS_KERNEL_OUT/tree/vmlinux" "$version"
for k in "${kbuilds[@]}"; do
    ((!player)) || break
    step kernel/build.sh "$k"
    step player/dev/mapkeep.sh --kernel "$FUNEOS_KERNEL_OUT/tree-$k/vmlinux" "$version"
done
for b in "${boards[@]}"; do
    board_facts "$b"
    step env BOARD="$b" player/build.sh "$board_arch"
    devctl_check "$repo/$board_outdir/$board_arch/funeos" "$board_outdir/$board_arch/funeos" 0
    step env BOARD="$b" player/build.sh host
    if ((!player)) && [[ -n ${prevs[$b]} ]]; then
        [[ -n $kept ]] || kept=$(awk '$1 == "kept" && NF == 2 {print $2}' "$siteconf" 2> /dev/null)
        kind_prev "$repo/$board_image/image.conf" "$b" "$version" "$("$repo/build/sign/fwseq.sh" "$version")" \
            "${files[$b]}" "$ledger" "$kept" "$repo/$board_outdir/host/funeos-fwsig" "${FUNEOS_RELEASE_PREV_TAG:-}" \
            "${FUNEOS_RELEASE_PREV_DIR:-}" "${FUNEOS_SIGN_GIT:-}"
        echo "release-build: $b prev input: $kp_rec" | tee -a "$log"
        if [[ -n $kp_env ]]; then
            step env BOARD="$b" "$kp_env" "$board_image/fw.sh" all
        else
            step env BOARD="$b" "$board_image/fw.sh" all
        fi
        rf=$repo/work/out/${files[$b]}
        [[ -f $rf ]] || die "$board_image/fw.sh all left no $rf"
        printf '%s %s\n' "$(sha256sum < "$rf" | cut -c1-64)" "$kp_rec" > "$rf.prev"
    elif ((!player)); then
        step env BOARD="$b" "$board_image/fw.sh" all
    elif [[ -f $board_image/image.conf && $(awk '$1 == "base" {print $4}' "$board_image/image.conf") == scratch ]]; then
        step env BOARD="$b" "$board_image/fw.sh" unpack
    elif [[ -f $board_image/image.conf && $(awk '$1 == "base" {print $2}' "$board_image/image.conf") == stage ]]; then
        step env BOARD="$b" "$board_image/fw.sh" inputs
    elif [[ -f $board_image/image.conf && -n $(awk '$1 == "unpack"' "$board_image/image.conf") ]]; then
        step env BOARD="$b" "$board_image/fw.sh" inputs
    fi
    if ((player)) && [[ $("$repo/build/lib/trait.sh" "$b" kUpdateKind) == NwRec ]]; then
        step env BOARD="$b" "$board_image/fw.sh" writer
    fi
done
elfs=()
for b in "${boards[@]}"; do
    board_facts "$b"
    step player/dev/mapkeep.sh --class image "$board_outdir/$board_arch"
    elfs+=("$repo/$board_outdir/$board_arch/funeos")
    if [[ -f $repo/$board_outdir/gen/scrobkey_data.cpp ]]; then
        lfm_holds "$repo/$board_outdir/$board_arch/funeos" || die "$b's player holds no Last.fm pair"
    fi
done
scan=()
for e in "$repo"/* "$repo"/.[!.]*; do
    if [[ -e $e && ${e##*/} != work && ${e##*/} != .git ]]; then
        scan+=("$e")
    fi
done
lfm_scan "${scan[@]}" || die "the raw Last.fm pair is in the mirror's files"
echo "release-build: no raw Last.fm pair in the mirror's files outside work" | tee -a "$log"
if ((player)); then
    echo "release-build: $version rev $rev, players ${elfs[*]}"
    exit 0
fi
for u in "${upts[@]}"; do
    sha256sum "$repo/work/out/$u" | tee "$repo/$u.sha256"
    printf '%s %s lastfm stages scanned\n' "$(sha256sum < "$repo/work/out/$u" | cut -c1-64)" "$u" > "$repo/$u.keyscan"
done
grep -E '^fw-[a-z0-9]+: warn: ' "$log" | LC_ALL=C sort -u | sed 's/^/release-build: /' || true
echo "release-build: $version rev $rev, ${upts[*]/#/$repo/work/out/}"
