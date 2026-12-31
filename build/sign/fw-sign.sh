#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
key=${FUNEOS_SIGN_KEY:-$HOME/keystores/funeos-firmware/funeos-firmware.pem}
review=${FUNEOS_SIGN_REVIEW:-$HOME/review/funeos/release}
die() {
    echo "fw-sign: $*" >&2
    exit 1
}
. "$repo/build/sign/signer.sh"
. "$repo/build/lib/identity.sh"
signer_paths signed.txt
if [[ -n ${FUNEOS_SIGN_REVIEW:-} ]]; then
    inscratch "$review" || die "FUNEOS_SIGN_REVIEW $review is not under fw-sign-test.sh's scratch dir $scratch/fwsign.*"
    review=$(realpath -m "$review")
fi
[[ $# == 4 ]] || { echo "usage: fw-sign.sh TAG BOARD MIRROR_A MIRROR_B" >&2; exit 2; }
tag=$1 board=$2 a=$(cd "$3" && pwd) b=$(cd "$4" && pwd)
[[ $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] || die "$tag is not an exact tag vX.Y.Z or vX.Y.Z.N"
resign=${FUNEOS_SIGN_RESIGN:-}
[[ -z $resign || $resign =~ ^[0-9a-f]{64}$ ]] || die "FUNEOS_SIGN_RESIGN $resign is not a .sig sha256"
. "$repo/player/dev/boards.sh"
board_facts "$board" 2> /dev/null && "$repo/build/lib/facts.sh" "$board" >&2 && kind_file "$repo" "$board" &&
    [[ -n $kf_name ]] || die "board $board, want a board of player/board/boards.txt with an update file"
name=$kf_name
seq=$("$repo/build/sign/fwseq.sh" "$tag")
[[ $seq != 0 ]] || die "$tag gives no seq"
mirrors
tag_kind image "it is a player update, and a board joins only an image version"
img=$a/work/out/$name
[[ -f $img && -f $b/work/out/$name ]] || die "no $name in both mirrors' work/out"
trap 'rm -rf ${sc_dir:+"$sc_dir"}' EXIT
sign_copy "$img" "$a/work/out"
img=$sc_file
sa=$(sha256sum < "$img" | cut -c1-64)
sb=$(sha256sum < "$b/work/out/$name" | cut -c1-64)
[[ $sa == "$sb" ]] || die "the mirrors' images differ: $sa and $sb"
for m in "$a" "$b"; do
    [[ -f $m/$name.sha256 && ! -L $m/$name.sha256 ]] || die "no $m/$name.sha256, the sum release-build.sh writes"
    read -r rh rf < "$m/$name.sha256" &&
        [[ $(wc -l < "$m/$name.sha256") == 1 && $rh == "$sa" && ${rf##*/} == "$name" ]] ||
        die "$m/$name.sha256 is not the sum $sa of the mirrors' $name: release-build.sh did not build it"
    [[ -f $m/$name.keyscan && ! -L $m/$name.keyscan ]] || die "no $m/$name.keyscan, the Last.fm scan record"
    read -r kh kf kr < "$m/$name.keyscan" &&
        [[ $(wc -l < "$m/$name.keyscan") == 1 && $kh == "$sa" && $kf == "$name" && $kr == "lastfm stages scanned" ]] ||
        die "$m/$name.keyscan is not the Last.fm scan record of $sa"
done
kind_devroot "$img"
st=("$repo/build/sign/fwstate.py")
image_devctl_check "$kf_kind" "$img" "$a" "$a/$board_image/fw.sh" "$a/work/out" "$board" ||
    die "the dev control check of $a/work/out/$name failed"
if ((kf_id)); then
    id=$(python3 "${st[@]}" id --image "$img") || die "no funeos.id in $img"
    idf() { awk -v k="$1" '$1 == k {print $2}' <<< "$id"; }
    [[ $(idf board) == "$board" && $(idf version) == "$tag" && $(idf seq) == "$seq" ]] ||
        die "$img funeos.id names $(idf board) $(idf version) seq $(idf seq), not $board $tag seq $seq"
fi
if ((kf_seq)); then
    fs=$("$a/$board_image/fw.sh" seq "$img") || die "$board_image/fw.sh seq refuses $img"
    [[ $fs == none || $fs == "$seq" ]] || die "$img carries seq $fs, not the seq $seq of $tag"
fi
[[ -r $key ]] || die "no key $key"
keytables
read -r kid point < <(python3 "${st[@]}" pub --key "$key")
[[ -f $a/build/sign/fw-keys/$kid.pub && $(cat "$a/build/sign/fw-keys/$kid.pub") == "$point" ]] ||
    die "the key $kid is not in $a/build/sign/fw-keys"
key_row firmware
fwsig=${FUNEOS_FWSIG:-$a/$board_outdir/host/funeos-fwsig}
held=$a/work/out/.fw-sign-held/$tag-$board
sign() { python3 "${st[@]}" sign --key "$key" --board "$board" --version "$tag" --seq "$seq" --image "$1" --out "$2" "${@:3}"; }
sha() { sha256sum < "$1" | cut -c1-64; }
sums() {
    if ((kf_trailer)); then
        printf '%s  %s\n%s  %s.sig\niso %s\nkey %s\nrev %s\nseq %s\n' "$(sha "$1/$name")" "$name" "$(sha "$1/$name.sig")" \
            "$name" "$sa" "$kid" "$(field "$a" rev)" "$seq"
    elif ((kf_inside)); then
        printf '%s  %s\n%s  %s.sig\nbuilt %s\nkey %s\nrev %s\nseq %s\n' "$(sha "$1/$name")" "$name" \
            "$(sha "$1/$name.sig")" "$name" "$sa" "$kid" "$(field "$a" rev)" "$seq"
    else
        printf '%s  %s\n%s  %s.sig\nkey %s\nrev %s\nseq %s\n' "$sa" "$name" "$(sha "$1/$name.sig")" "$name" "$kid" \
            "$(field "$a" rev)" "$seq"
    fi
}
checks() {
    if ((kf_inside)); then
        "$fwsig" --sidecar "$1/$name" "$1/$name.sig" "$seq" || die "$fwsig refuses the statement over $1/$name"
        python3 "${st[@]}" check --image "$1/$name" --statement "$1/$name.sig" --board "$board" ||
            die "$1/$name.sig does not check over $1/$name"
        python3 "${st[@]}" outside --image "$1/$name" --out "$1/$name.built" --statement "$1/$name.in" > /dev/null &&
            cmp -s "$1/$name.built" "$img" && cmp -s "$1/$name.in" "$1/$name.s1" ||
            die "$1/$name without its inner statement is not $img"
        rm -f "$1/$name.built" "$1/$name.in"
        python3 "${st[@]}" check --head --image "$1/$name" --statement "$1/$name.s1" --board "$board" ||
            die "the inner statement does not check over the head of $1/$name"
        python3 "${st[@]}" same "$1/$name.s1" "$1/$name.sig" ||
            die "the inner statement and $1/$name.sig name another key, board, version or seq"
        cmp -s "$1/$name.sha256" <(printf '%s  %s\n' "$(sha "$1/$name")" "$name") ||
            die "$1/$name.sha256 is not the sum of $1/$name"
        [[ -z $kp_rec ]] || kind_prev_check "$1/$name.prev" "$1/$name"
        return 0
    fi
    if ((!kf_trailer)); then
        "$fwsig" "$img" "$1/$name.sig" "$seq" || die "$fwsig refuses the statement over $img"
        return 0
    fi
    "$fwsig" "$1/$name" /dev/null "$seq" || die "$fwsig refuses the trailer of $1/$name"
    "$fwsig" --sidecar "$1/$name" "$1/$name.sig" "$seq" || die "$fwsig --sidecar refuses S2 over $1/$name"
    python3 "${st[@]}" same "$1/$name.s1" "$1/$name.sig" || die "S1 and S2 name another key, board, version or seq"
    python3 "${st[@]}" strip --image "$1/$name" --out "$1/$name.iso" > /dev/null && cmp -s "$1/$name.iso" "$img" ||
        die "strip of $1/$name does not give back $img"
    rm -f "$1/$name.iso"
    cmp -s "$1/$name.sha256" <(printf '%s  %s\n' "$(sha "$1/$name")" "$name") || die "$1/$name.sha256 is not the sum of $1/$name"
}
publish() {
    mkdir -p "$review/$tag"
    tee "$review/$tag/sums-$board.txt" < "$held/sums"
    if ((kf_trailer || kf_inside)); then
        mkdir -p "$a/$kf_dir" "$b/$kf_dir"
        [[ ! -f $held/$name.prev ]] || cp "$held/$name.prev" "$b/$kf_dir/"
        [[ ! -f $held/$name.prev ]] || cp "$held/$name.prev" "$a/$kf_dir/"
        cp "$held/$name" "$held/$name.sig" "$held/$name.sha256" "$b/$kf_dir/"
        cp "$held/$name" "$held/$name.sig" "$held/$name.sha256" "$a/$kf_dir/"
        rm -rf "${held:?}"
        echo "fw-sign: $a/$kf_dir/$name $a/$kf_dir/$name.sig"
    else
        cp "$held/$name.sig" "$b/$kf_dir/$name.sig"
        cp "$held/$name.sig" "$a/$kf_dir/$name.sig"
        rm -rf "${held:?}"
        echo "fw-sign: $a/$kf_dir/$name.sig"
    fi
}
ledger_open "6 8"
kept=$(awk '$1 == "kept" && NF == 2 {print $2}' "$HOME/.config/funeos/site.conf" 2> /dev/null) || kept=
kind_prev "$a/$board_image/image.conf" "$board" "$tag" "$seq" "$name" "$ledger" "$kept" "$fwsig" \
    "${FUNEOS_RELEASE_PREV_TAG:-}" "${FUNEOS_RELEASE_PREV_DIR:-}" "$gitdir"
if [[ -n $kp_rec ]]; then
    kind_prev_check "$a/work/out/$name.prev" "$img"
    kind_prev_check "$b/work/out/$name.prev" "$b/work/out/$name"
fi
((!firstsig)) || ! compgen -G "$review/*/sums-*.txt" > /dev/null ||
    die "no $ledger and no backup host copy, but $review holds sums-<board>.txt files: a release was signed; restore the ledger here and on the backup host from a backup"
if [[ -f $ledger ]]; then
    line=$(awk -v t="$tag" -v b="$board" '$1 == t && $2 == b' "$ledger" | tail -n 1)
    if [[ -n $line && -z $resign ]]; then
        [[ -f $held/$name.sig && -f $held/sums && $(sha "$held/$name.sig") == "$(awk '{print $5}' <<< "$line")" &&
            $(awk '{print NF}' <<< "$line") == "$kf_fields" &&
            ($kf_inside == 0 || -f $held/$name) && ($kf_trailer == 0 || (-f $held/$name && $(sha "$held/$name") == "$(awk '{print $7}' <<< "$line")")) ]] ||
            die "$tag is already signed for $board in $ledger"
        checks "$held"
        cmp -s "$held/sums" <(sums "$held") || die "the held $held/sums is not the record of $held/$name.sig"
        echo "fw-sign: $tag $board is in $ledger and its backup host copy, finishing from $held" >&2
        publish
        exit 0
    fi
    [[ -z $resign || -z $line || ! -f $held/$name.sig || $(sha "$held/$name.sig") != "$(awk '{print $5}' <<< "$line")" ]] ||
        die "$held holds the $tag $board signing $ledger ends with: run again without FUNEOS_SIGN_RESIGN to finish it"
    ledger_order "$line" ""
    ledger_newest 4 6
fi
ledger_hold signed-player.txt
pl=${ledger%/*}/signed-player.txt
hp=${host#*:}/signed-player.txt
psum=$(backup_host "if [ -e '$hp' ]; then sha256sum < '$hp'; else echo none; fi" < /dev/null) &&
    [[ $psum == none || $psum =~ ^[0-9a-f]{64}[[:space:]]+-$ ]] ||
    die "the backup host copy $host/signed-player.txt could not be read"
if [[ -f $pl ]]; then
    [[ $psum != none ]] || die "$pl has no backup host copy $host/signed-player.txt: push it there, then sign again"
    [[ ${psum:0:64} == "$(sha "$pl")" ]] || die "$pl is not its backup host copy $host/signed-player.txt;" \
        "compare them and copy the one that holds every signing over the other"
    ! awk -v t="$tag" '$1 == t {f = 1} END {exit !f}' "$pl" ||
        die "$pl names $tag: it is a player update, and a board joins only an image version"
    bl=$(awk -v b="$board" '$2 == b && ($3 !~ /^[1-9][0-9]*$/ || length($3) > 10 ||
        $1 !~ /^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$/) {print; exit}' "$pl") || die "cannot read $pl"
    [[ -z $bl ]] || die "bad $board line in $pl: $bl"
    pseq=$(awk -v b="$board" '$2 == b && $3 + 0 >= s {s = $3 + 0; f = 1} END {if (f) print s}' "$pl") ||
        die "cannot read $pl"
    pw=signed
    if [[ -n $pseq ]] && ((seq <= pseq)); then
        pts=$(awk -v b="$board" '$2 == b {print $1}' "$pl" | LC_ALL=C sort -u) || die "cannot read $pl"
        pt=()
        [[ -z $pts ]] || mapfile -t pt <<< "$pts"
        kind_published "$board" "$gitdir" "${pt[@]}"
        pseq=$(awk -v b="$board" -v p="$kr_pub" '$2 == b && index(p, " " $1 " ") && $3 + 0 >= s {s = $3 + 0; f = 1}
            END {if (f) print s}' "$pl") || die "cannot read $pl"
        pw=published
    fi
    [[ -z $pseq ]] || ((seq > pseq)) || die "seq $seq is not above the highest $pw $board player seq $pseq"
fi
[[ -f $pl || $psum == none ]] ||
    die "no $pl, the backup host holds a copy $host/signed-player.txt: restore it, check its sha256, then sign again"
[[ -z $resign || -f $ledger ]] || die "FUNEOS_SIGN_RESIGN is set and there is no $ledger"
[[ ! -e $held ]] || die "$held is left from a signing of $tag $board that $ledger does not hold; read it, then remove it"
mkdir -p "${held%/*}"
w=$(mktemp -d "$a/work/out/.fw-sign.XXXXXX")
trap 'rm -rf "${w:?}" ${sc_dir:+"$sc_dir"}' EXIT
if ((kf_trailer)); then
    sign "$img" "$w/$name.s1"
    "$fwsig" "$img" "$w/$name.s1" "$seq" || die "$fwsig refuses S1 over $img"
    python3 "${st[@]}" embed --image "$img" --statement "$w/$name.s1" --out "$w/$name"
    sign "$w/$name" "$w/$name.sig"
    printf '%s  %s\n' "$(sha "$w/$name")" "$name" > "$w/$name.sha256"
    checks "$w"
    line="$tag $board $seq $kid $(sha "$w/$name.sig") $kt $(sha "$w/$name") $sa"
elif ((kf_inside)); then
    sign "$img" "$w/$name.s1" --head
    python3 "${st[@]}" inside --image "$img" --statement "$w/$name.s1" --out "$w/$name"
    sign "$w/$name" "$w/$name.sig"
    printf '%s  %s\n' "$(sha "$w/$name")" "$name" > "$w/$name.sha256"
    [[ -z $kp_rec ]] || printf '%s %s\n' "$(sha "$w/$name")" "$kp_rec" > "$w/$name.prev"
    checks "$w"
    line="$tag $board $seq $kid $(sha "$w/$name.sig") $kt"
else
    sign "$img" "$w/$name.sig"
    checks "$w"
    line="$tag $board $seq $kid $(sha "$w/$name.sig") $kt"
fi
sums "$w" > "$w/sums"
rc=0
ledger_add "$line" || rc=$?
((rc != 1 && rc != 3)) || die "$(ledger_why "$rc")"
mv "$w" "$held"
trap 'rm -rf ${sc_dir:+"$sc_dir"}' EXIT
((rc == 0)) || die "$(ledger_why "$rc"): $(ledger_again)${resign:+ without FUNEOS_SIGN_RESIGN}, it finishes from the statement held in $held"
publish
