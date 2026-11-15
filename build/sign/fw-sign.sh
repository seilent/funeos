#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
key=${FUNEOS_SIGN_KEY:-$HOME/keystores/funeos-firmware/funeos-firmware.pem}
gitdir=${FUNEOS_SIGN_GIT:-$repo}
ledger=${FUNEOS_SIGN_LEDGER:-$(dirname "$key")/signed.txt}
review=${FUNEOS_SIGN_REVIEW:-$HOME/review/funeos/release}
die() {
    echo "fw-sign: $*" >&2
    exit 1
}
[[ $# == 4 ]] || { echo "usage: fw-sign.sh TAG BOARD MIRROR_A MIRROR_B" >&2; exit 2; }
tag=$1 board=$2 a=$(cd "$3" && pwd) b=$(cd "$4" && pwd)
[[ $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "$tag is not an exact vX.Y.Z tag"
. "$repo/player/dev/boards.sh"
board_facts "$board" 2> /dev/null && "$repo/build/lib/facts.sh" "$board" >&2 &&
    name=$("$repo/build/lib/trait.sh" "$board" kUpdateFile) && [[ -n $name ]] &&
    kind=$("$repo/build/lib/trait.sh" "$board" kUpdateKind) ||
    die "board $board, want a board of player/board/boards.txt with an update file"
[[ $a != "$b" ]] || die "the two mirrors are one dir"
seq=$("$repo/build/sign/fwseq.sh" "$tag")
[[ $seq != 0 ]] || die "$tag gives no seq"
field() { awk -v k="$2" '$1 == k {print $2}' "$1/.funeos-release" 2> /dev/null; }
for m in "$a" "$b"; do
    [[ $(field "$m" version) == "$tag" ]] || die "$m was not built from git archive $tag (.funeos-release)"
done
[[ $(field "$a" rev) =~ ^[0-9a-f]{40}$ && $(field "$a" rev) == "$(field "$b" rev)" ]] || die "the mirrors hold other revs"
want=$(git -C "$gitdir" rev-parse --verify -q "$tag^{commit}") || die "no tag $tag in $gitdir (FUNEOS_SIGN_GIT)"
[[ $(field "$a" rev) == "$want" ]] || die "the mirrors hold rev $(field "$a" rev), the tag $tag is $want"
img=$a/work/out/$name
[[ -f $img && -f $b/work/out/$name ]] || die "no $name in both mirrors' work/out"
sa=$(sha256sum < "$img" | cut -c1-64)
sb=$(sha256sum < "$b/work/out/$name" | cut -c1-64)
[[ $sa == "$sb" ]] || die "the mirrors' images differ: $sa and $sb"
st=("$repo/build/sign/fwstate.py")
if [[ $kind == V1Ota ]]; then
    id=$(python3 "${st[@]}" id --image "$img") || die "no funeos.id in $img"
    idf() { awk -v k="$1" '$1 == k {print $2}' <<< "$id"; }
    [[ $(idf board) == "$board" && $(idf version) == "$tag" && $(idf seq) == "$seq" ]] ||
        die "$img funeos.id names $(idf board) $(idf version) seq $(idf seq), not $board $tag seq $seq"
fi
[[ -r $key ]] || die "no key $key"
pubs() {
    [[ -d $1/build/sign/$2 ]] || return 0
    (cd "$1/build/sign" && find "$2" -maxdepth 1 -name '*.pub' -type f | LC_ALL=C sort)
}
tables() {
    local d
    for d in fw-keys svc-keys; do
        pubs "$1" "$d" | (cd "$1/build/sign" && xargs -r sha256sum)
    done | sha256sum | cut -c1-64
}
ids() {
    local d l
    for d in fw-keys svc-keys; do
        l=$(pubs "$1" "$d" | sed 's|^.*/||; s|\.pub$||' | tr '\n' ' ')
        l=${l% }
        echo "fw-sign: $1 $d: ${l:-none}" >&2
    done
}
for m in "$a" "$b"; do
    for d in fw-keys svc-keys; do
        [[ ! -L $m/build/sign/$d ]] || die "$m/build/sign/$d is a symlink, want a directory"
        [[ -d $m/build/sign/$d ]] || continue
        x=$(cd "$m/build/sign" && find "$d" -maxdepth 1 -name '*.pub' ! -type f | LC_ALL=C sort | tr '\n' ' ')
        [[ -z $x ]] || die "$m/build/sign/$d holds a .pub that is not a regular file: ${x% }"
    done
done
kt=$(tables "$a")
[[ $kt == "$(tables "$b")" ]] || { ids "$a"; ids "$b"; die "the mirrors' key tables differ"; }
rot=${FUNEOS_SIGN_ROTATION:-}
[[ -z $rot || $rot == "$kt" ]] ||
    { ids "$a"; die "FUNEOS_SIGN_ROTATION $rot is not the key table hash $kt of the mirrors"; }
if [[ -f $ledger ]]; then
    ! awk -v t="$tag" -v b="$board" '$1 == t && $2 == b {f = 1} END {exit !f}' "$ledger" ||
        die "$tag is already signed for $board in $ledger"
    last=$(awk -v b="$board" '$2 == b' "$ledger" | tail -n 1)
    if [[ -n $last ]]; then
        lseq=$(awk '{print $3}' <<< "$last")
        [[ $lseq =~ ^[0-9]+$ ]] || die "bad $board line in $ledger"
        ((seq > lseq)) || die "seq $seq is not above the last signed $board seq $lseq"
        ((seq / 1000000 <= lseq / 1000000 + 1)) ||
            die "seq $seq jumps more than one major above the last signed $board seq $lseq"
    fi
    newest=$(tail -n 1 "$ledger")
    lkt=$(awk '{print $6}' <<< "$newest")
    [[ $kt == "$lkt" || -n $rot ]] || {
        ids "$a"
        die "key tables changed since $(awk '{print $1, $2}' <<< "$newest") ($lkt to $kt); a planned rotation sets FUNEOS_SIGN_ROTATION to the new table hash"
    }
fi
read -r kid point < <(python3 "$repo/build/sign/fwstate.py" pub --key "$key")
[[ -f $a/build/sign/fw-keys/$kid.pub && $(cat "$a/build/sign/fw-keys/$kid.pub") == "$point" ]] ||
    die "the key $kid is not in $a/build/sign/fw-keys"
fwsig=${FUNEOS_FWSIG:-$a/$board_outdir/host/funeos-fwsig}
sign() { python3 "${st[@]}" sign --key "$key" --board "$board" --version "$tag" --seq "$seq" --image "$1" --out "$2"; }
mkdir -p "$review/$tag"
if [[ $kind != V1Ota ]]; then
    sig=$img.sig
    sign "$img" "$sig"
    "$fwsig" "$img" "$sig" "$seq" || die "$fwsig refuses $sig"
    cp "$sig" "$b/work/out/$name.sig"
    ss=$(sha256sum < "$sig" | cut -c1-64)
    printf '%s  %s\n%s  %s.sig\nkey %s\nrev %s\nseq %s\n' "$sa" "$name" "$ss" "$name" "$kid" "$(field "$a" rev)" "$seq" |
        tee "$review/$tag/sums-$board.txt"
    echo "$tag $board $seq $kid $ss $kt" >> "$ledger"
    echo "fw-sign: $sig"
    exit 0
fi
rel=$a/work/out/release
out=$rel/$name
mkdir -p "$rel" "$b/work/out/release"
sign "$img" "$out.s1"
"$fwsig" "$img" "$out.s1" "$seq" || die "$fwsig refuses S1 over $img"
python3 "${st[@]}" embed --image "$img" --statement "$out.s1" --out "$out"
sign "$out" "$out.sig"
"$fwsig" "$out" /dev/null "$seq" || die "$fwsig refuses the trailer of $out"
"$fwsig" --sidecar "$out" "$out.sig" "$seq" || die "$fwsig --sidecar refuses S2 over $out"
python3 "${st[@]}" same "$out.s1" "$out.sig" || die "S1 and S2 name another key, board, version or seq"
python3 "${st[@]}" strip --image "$out" --out "$out.iso" > /dev/null && cmp -s "$out.iso" "$img" ||
    die "strip of $out does not give back $img"
rm -f "$out.iso" "$out.s1"
se=$(sha256sum < "$out" | cut -c1-64)
ss=$(sha256sum < "$out.sig" | cut -c1-64)
printf '%s  %s\n' "$se" "$name" > "$out.sha256"
cp "$out" "$out.sig" "$out.sha256" "$b/work/out/release/"
printf '%s  %s\n%s  %s.sig\niso %s\nkey %s\nrev %s\nseq %s\n' "$se" "$name" "$ss" "$name" "$sa" "$kid" "$(field "$a" rev)" \
    "$seq" | tee "$review/$tag/sums-$board.txt"
echo "$tag $board $seq $kid $ss $kt $se $sa" >> "$ledger"
echo "fw-sign: $out $out.sig"
