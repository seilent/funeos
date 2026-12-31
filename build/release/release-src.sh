#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
shopt -s nullglob

repo=$(cd "$(dirname "$0")/../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
export FUNEOS_KERNEL_OUT=${FUNEOS_KERNEL_OUT:-$repo-kernel-out}
export FUNEOS_R4_DEVROOT=0 FUNEOS_A30_DEVROOT=0
die() {
    echo "release-src: $*" >&2
    exit 1
}
. "$repo/build/sign/kinds.sh"
[[ $# == 1 ]] || { echo "usage: release-src.sh OUT_DIR" >&2; exit 2; }
mkdir -p "$1"
dst=$(cd "$1" && pwd)
[[ -z $(ls -A "$dst") ]] || die "$dst is not empty"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/release-src.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT

awk -F'|' '
    function fail(m) {print "THIRD_PARTY.md:" NR ": " m > "/dev/stderr"; bad = 1; exit 1}
    !/^\|/ {col = 0; head = 1; next}
    head {
        head = 0
        ver = 0
        for (i = 2; i < NF; i++) {
            f = $i
            gsub(/^ +| +$/, "", f)
            if (f == "Source asset") col = i
            if (f == "Version") ver = 1
        }
        if (ver && !col) fail("component table with no Source asset column")
        next
    }
    /^\|-/ {next}
    col {
        c = $col
        out = ""
        d = 0
        for (i = 1; i <= length(c); i++) {
            ch = substr(c, i, 1)
            if (ch == "(") d++
            else if (ch == ")") {if (--d < 0) fail("unbalanced parentheses")}
            else if (!d) out = out ch
        }
        if (d) fail("unbalanced parentheses")
        n = 0
        while (match(out, /`[^`]+`/)) {
            print substr(out, RSTART + 1, RLENGTH - 2)
            out = substr(out, RSTART + RLENGTH)
            n++
        }
        t = c
        sub(/^ +/, "", t)
        if (!n && t !~ /^not attached/) fail("row with no source asset and no not attached")
    }
    END {if (bad) exit 1}
' "$repo/THIRD_PARTY.md" > "$tmp/list" || die "THIRD_PARTY.md has a Source asset cell it cannot read"
sort -u "$tmp/list" > "$tmp/assets"
[[ -s $tmp/assets ]] || die "no source assets in THIRD_PARTY.md"
. "$repo/build/lib/kasset.sh"
kcheck "$repo/THIRD_PARTY.md" || die "THIRD_PARTY.md has a Kernel section heading that names no update file"

scripts=("$repo"/player/build.sh "$repo"/player/pins.sh "$repo"/player/*/build.sh "$repo"/build/*/*.sh "$repo"/build/pkg/*/build.sh
    "$repo"/build/*/image.conf "$repo"/installer/deps.txt "$repo"/kernel/initramfs-*/build.sh)
grep -ohE '\b[0-9a-f]{64}\b' "${scripts[@]}" | sort -u > "$tmp/pins"
pincheck() {
    local f=$1 n=${2%%.tar.*} s own
    s=$(sha256sum < "$f" | cut -c1-64)
    own=$({ grep -hiF -- "$n" "${scripts[@]}" || true; } | { grep -oE '\b[0-9a-f]{64}\b' || true; } | sort -u)
    if [[ -n $own ]]; then
        grep -qxF "$s" <<< "$own" || die "$f is not the pin of $n"
        echo "release-src: $2 matches its own pin"
    else
        grep -qxF "$s" "$tmp/pins" || die "$f is not pinned in a build script"
        echo "release-src: $2 matches a pin (no line names it)"
    fi
}

"$repo/player/bt/build.sh" source "$dst"

named=
[[ ! -f $repo/.funeos-release ]] || named=$(awk '$1 == "board" {$1 = ""; print substr($0, 2)}' "$repo/.funeos-release")
[[ $named =~ ^([a-z0-9]+( [a-z0-9]+)*)?$ ]] || die "$repo/.funeos-release has a board line other than board names"
. "$repo/player/dev/boards.sh"
kern=0 seen= ups= ksrcs=() kassets=() kbuilds=()
for b in $(board_names); do
    board_facts "$b" || die "player/board/boards.txt row $b"
    if [[ -n $named ]]; then
        [[ " $named " == *" $b "* ]] || continue
        [[ $board_image != - && $board_legs != halted ]] || die "$repo/.funeos-release names $b, a board with no image or halted"
        seen+=${seen:+ }$b
    elif [[ $board_image == - || $board_legs == halted ]]; then
        continue
    fi
    recipe=$repo/$board_image/image.conf
    k= kt= ka=
    if [[ -f $recipe ]]; then
        ! awk '$1 == "kernel" {f = 1} END {exit !f}' "$recipe" || kern=1
        kl=$(awk '$1 == "kbuild" {$1 = ""; print substr($0, 2)}' "$recipe")
        [[ $kl =~ ^([a-z0-9]+)?$ ]] || die "$recipe has a kbuild line other than one kernel/build.sh level"
        [[ -z $kl ]] || kbuilds+=("$kl")
        k=$(awk '$1 == "ksrc" {$1 = ""; print substr($0, 2)}' "$recipe")
        [[ $k != *$'\n'* ]] || die "$recipe has more than one ksrc line"
        kt=$(awk '$1 == "ktree" {print $2}' "$recipe")
        ka=$(awk '$1 == "kassets" {$1 = ""; print substr($0, 2)}' "$recipe")
    fi
    FUNEOS_PLAYER_OUT=$tmp/po "$repo/build/lib/facts.sh" "$b" || die "build/lib/facts.sh $b failed"
    FUNEOS_PLAYER_OUT=$tmp/po kind_file "$repo" "$b" || die "build/lib/trait.sh reads no release file of $b"
    u=$kf_name
    [[ -z $u ]] || kind_devroot "$repo/$kf_dir/$u"
    [[ -z $u || $kf_inside == 0 ]] || kind_devroot "$repo/work/out/$u"
    ups+=" $u"
    [[ -z $k ]] || ksrcs+=("$b ${u:--} ${kt:--} $k")
    [[ -z $ka || ($ka =~ ^build/[a-z0-9/]+/build\.sh$ && -f $repo/$ka) ]] ||
        die "$recipe has a kassets line other than one build/.../build.sh: $ka"
    [[ -z $ka || " ${kassets[*]} " == *" $ka "* ]] || kassets+=("$ka")
done
[[ $seen == "$named" ]] || die "$repo/.funeos-release names $named, the rows of player/board/boards.txt give $seen"
if ((kern)); then
    want=$("$repo/kernel/build.sh" hash)
    have=$(awk '$1 == "tree" {print $2}' "$FUNEOS_KERNEL_OUT/report.txt" 2> /dev/null || true)
    [[ $have == "$want" ]] || die "$FUNEOS_KERNEL_OUT is built from tree ${have:-none}, kernel/ is $want, run kernel/build.sh all"
    "$repo/kernel/build.sh" source "$dst"
fi
for k in "${kbuilds[@]}"; do
    want=$("$repo/kernel/build.sh" hash "$k")
    have=$(awk '$1 == "tree" {print $2}' "$FUNEOS_KERNEL_OUT/$k/report.txt" 2> /dev/null || true)
    [[ $have == "$want" ]] || die "$FUNEOS_KERNEL_OUT/$k is built from tree ${have:-none}, kernel/ is $want, run kernel/build.sh $k"
    ((kern)) || "$repo/kernel/build.sh" source "$dst" "$k"
done
kin=${FUNEOS_KSRC_IN:-$cache/src}
for k in "${ksrcs[@]}"; do
    read -r b u kt s n x <<< "$k"
    [[ $u != - ]] || die "$b has a ksrc line and no release file, so no Kernel section of THIRD_PARTY.md gives its sum"
    [[ $s =~ ^build/[a-z0-9/]+/source\.sh$ && -f $repo/$s && -f $repo/${s%/*}/build.sh && $n =~ ^[A-Za-z0-9._+-]+$ && -z $x ]] ||
        die "the ksrc line of $b is not SCRIPT INPUT: $k"
    h=$("$repo/${s%/*}/build.sh" hash) || die "${s%/*}/build.sh hash failed"
    [[ $h == "$kt" ]] || die "${s%/*}/ hashes to $h, the ktree line of the $b recipe is $kt"
    [[ -f $kin/$n ]] || die "no $kin/$n, the ksrc input $n of $b (FUNEOS_KSRC_IN, default $cache/src)"
    ksum=$(awk -v k="$n, sha256 \`" -v u="\`$u\`" '/^## / {s = / Kernel \(/ && index($0, u)}
        s {i = index($0, k); if (i) print substr($0, i + length(k), 64)}' "$repo/THIRD_PARTY.md" | LC_ALL=C sort -u)
    [[ $ksum =~ ^[0-9a-f]{64}$ ]] || die "the $u Kernel section of THIRD_PARTY.md gives the ksrc input $n of $b no one sha256"
    [[ $(sha256sum < "$kin/$n" | cut -c1-64) == "$ksum" ]] || die "$kin/$n is not sha256 $ksum (THIRD_PARTY.md)"
    "$repo/${s%/*}/build.sh" tree "$tmp/ksrc-$b" "$kin/$n" || die "${s%/*}/build.sh tree $kin/$n failed"
    "$repo/$s" "$tmp/ksrc-$b" "$dst" || die "$s failed"
    rm -rf "${tmp:?}/ksrc-$b"
done
for k in "${kassets[@]}"; do
    "$repo/$k" source "$dst" || die "$k source failed"
done

"$repo/player/build.sh" source
FUNEOS_PKG_ARCH=a32 "$repo/build/pkg/glibc.sh" source

FUNEOS_MTP_OUT=$tmp/mtp "$repo/player/mtp/build.sh" src
mtp=("$tmp"/mtp/*-funeos-src.tar.gz)
((${#mtp[@]} == 1)) || die "player/mtp/build.sh src wrote no source tarball"
cp "${mtp[0]}" "$dst/"

qr_rev=$(sed -n 's/^qr_rev=//p' "$repo/player/build.sh")
[[ $qr_rev =~ ^[0-9a-f]{40}$ ]] || die "no qr_rev in player/build.sh"
drflac_rev=$(sed -n 's/^drflac_rev=//p' "$repo/player/audio/build.sh")
[[ $drflac_rev =~ ^[0-9a-f]{10}$ ]] || die "no drflac_rev in player/audio/build.sh"
missing=0
: > "$tmp/keep"
while read -r n; do
    if kasset "$repo/THIRD_PARTY.md" "$n" "$ups"; then
        echo "release-src: $n left out, named only in the Kernel sections of boards not in this release"
        continue
    fi
    if [[ $n == *'<'* ]]; then
        p=${n/<*>/*}
        m=("$dst"/$p)
        if ((${#m[@]} == 1)); then
            basename "${m[0]}" >> "$tmp/keep"
            continue
        fi
    elif [[ -f $dst/$n ]]; then
        echo "$n" >> "$tmp/keep"
        continue
    else
        src=
        for c in "$cache/src/qrcodegen-${qr_rev:0:8}/$n" "$cache/inc/dr_flac-$drflac_rev/$n" "$cache/$n" \
            "$cache/src/$n" "$cache/inc/$n" "$cache/adbd/$n" \
            "$cache/adbd/mincrypt/$n"; do
            [[ -f $c ]] && src=$c && break
        done
        [[ $n == OFL.txt ]] && src=$cache/Selawik-LICENSE.txt
        if [[ -f $src ]]; then
            pincheck "$src" "$(basename "$src")"
            cp "$src" "$dst/$n"
            echo "$n" >> "$tmp/keep"
            continue
        fi
    fi
    echo "release-src: missing $n" >&2
    missing=$((missing + 1))
done < "$tmp/assets"

while read -r n sha; do
    ! kasset "$repo/THIRD_PARTY.md" "$n" "$ups" || continue
    [[ -f $dst/$n && $(sha256sum < "$dst/$n" | cut -c1-64) == "$sha" ]] && continue
    echo "release-src: $n is not sha256 $sha (THIRD_PARTY.md)" >&2
    missing=$((missing + 1))
done < <({ grep -oE '`[^`]+` \([^)]*sha256 `[0-9a-f]{64}`' "$repo/THIRD_PARTY.md" || true; } |
    sed -E 's/^`([^`]+)`.*sha256 `([0-9a-f]{64})`$/\1 \2/')

((missing == 0)) || die "$missing source assets missing or wrong in $dst"
for f in "$dst"/*; do
    x=$(basename "$f")
    grep -qxF "$x" "$tmp/keep" && continue
    if kasset "$repo/THIRD_PARTY.md" "$(kentry "$repo/THIRD_PARTY.md" "$x")" "$ups"; then
        echo "release-src: $x left out, named only in the Kernel sections of boards not in this release"
    else
        echo "release-src: dropped $x, THIRD_PARTY.md does not name it"
    fi
    rm -f -- "${f:?}"
done
(cd "$dst" && find . -maxdepth 1 -type f ! -name SHA256SUMS -printf '%f\n' | sort | xargs sha256sum > SHA256SUMS)
cat "$dst/SHA256SUMS"
echo "release-src: $(wc -l < "$dst/SHA256SUMS") source assets in $dst"
