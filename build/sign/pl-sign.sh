#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
key=${FUNEOS_SIGN_KEY:-$HOME/keystores/funeos-firmware/funeos-firmware.pem}
review=${FUNEOS_SIGN_REVIEW:-$HOME/review/funeos/release}
die() {
    echo "pl-sign: $*" >&2
    exit 1
}
usage() {
    echo "usage: pl-sign.sh TAG BOARD PIN_TAG MIRROR_A MIRROR_B" >&2
    echo "       pl-sign.sh --helpers BOARD PIN_TAG MIRROR" >&2
    exit 2
}
. "$repo/build/sign/signer.sh"
mode=sign
if [[ ${1:-} == --helpers ]]; then
    [[ $# == 4 ]] || usage
    mode=helpers tag='' board=$2 pin=$3 a=$(cd "$4" && pwd)
else
    [[ $# == 5 ]] || usage
    tag=$1 board=$2 pin=$3 a=$(cd "$4" && pwd) b=$(cd "$5" && pwd)
fi
case $board in
    v1 | r1) excl=(usr/bin/funeos) ;;
    a105) die "board a105 needs its exclusion row (usr/bin/funeos usr/bin/funeos-gl) and the GL helper rules in pl-sign.sh" ;;
    *) die "board $board has no exclusion row in pl-sign.sh" ;;
esac
traits() {
    mkdir -p "$a/work/out"
    td=$(mktemp -d "$a/work/out/.pl-traits.XXXXXX")
    local -x FUNEOS_PLAYER_OUT=$td/player/out
    git -C "$gitdir" archive "$1" player build/lib | tar -x -C "$td" || die "no player/ and build/lib/ in git archive $1 of $gitdir"
    . "$td/player/dev/boards.sh"
    board_facts "$board" 2> /dev/null && "$td/build/lib/facts.sh" "$board" >&2 &&
        name=$("$td/build/lib/trait.sh" "$board" kUpdateFile) && [[ -n $name ]] &&
        [[ $("$td/build/lib/trait.sh" "$board" kUpdateKind) == V1Ota ]] &&
        [[ $("$td/build/lib/trait.sh" "$board" kPlayerPkg) == 1 ]] &&
        pname=$("$td/build/lib/trait.sh" "$board" kPlayerFile) && [[ -n $pname ]] ||
        die "board $board, want a V1Ota board of player/board/boards.txt at $1 with a player package file"
    rm -rf "${td:?}"
    td=''
}
[[ $pin =~ ^v[0-9]+\.[0-9]+\.(0|[0-9]+\.[0-9]+)$ ]] || die "$pin is not an exact image tag vX.Y.0 or vX.Y.Z.N"
pseq=$("$repo/build/sign/fwseq.sh" "$pin")
[[ $pseq != 0 ]] || die "$pin gives no seq"
pinrev=$(kind_board_rev "$gitdir" "$board" "$pin") || die "no refs/board/$board/$pin and no tag $pin in $gitdir (FUNEOS_SIGN_GIT)"
st=("$repo/build/sign/fwstate.py")
sha() { sha256sum < "$1" | cut -c1-64; }
pd='' w='' td=''
trap 'rm -rf ${pd:+"$pd"} ${w:+"$w"} ${td:+"$td"}' EXIT
cenv=(PATH="$PATH" HOME="$HOME")
for v in LANG LC_ALL CCACHE_DIR FUNEOS_CACHE; do
    [[ -z ${!v:-} ]] || cenv+=("$v=${!v}")
done
imagesh() {
    env -i "${cenv[@]}" b="$board" repo="$a" bash -c 'set -euo pipefail; . "$repo/build/lib/image.sh"; "$@"' imagesh "$@"
}
pin_tree() {
    local outs bad
    outs=$(grep -o '\${FUNEOS_[A-Z]*_OUT:-\$repo/player/[a-z0-9]*' "$a/build/lib/image.sh" | sed 's|.*/||' | LC_ALL=C sort -u) &&
        outs=$(grep -vx out <<< "$outs") || die "no FUNEOS_*_OUT default under player/ but player/out in $a/build/lib/image.sh"
    outs=${outs//$'\n'/ }
    bad=$(git -C "$gitdir" diff --no-renames --name-only "$pinrev" "$1" | awk -v x="$outs" '
        BEGIN {n = split(x, d, " ")}
        {ok = $0 == "build/release/changes.txt" || index($0, "player/") == 1; for (i = 1; i <= n; i++) if (index($0, "player/" d[i] "/") == 1) ok = 0}
        !ok') || die "git diff $pin $2 failed in $gitdir"
    [[ -z $bad ]] ||
        die "git diff $pin $2 names paths outside player/ and build/release/changes.txt or under player/{${outs// /,}}/: $(echo $bad)"
}
helpers() {
    local hout=$a/player/out-helpers log=$a/pl-helpers-$board.log putc
    putc=$(git -C "$gitdir" log -1 --format=%ct "$pinrev") && [[ $putc =~ ^[0-9]+$ ]] ||
        die "no commit time for $pin in $gitdir"
    [[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to the mirror's own cache"
    rm -rf "${hout:?}/$board"
    echo "pl-sign: BOARD=$board player/build.sh $board_arch in $a with the $pin version, seq and time $putc into $hout," \
        "then its player_files, log $log" >&2
    (cd "$a" && env -i "${cenv[@]}" BOARD="$board" FUNEOS_PLAYER_OUT="$hout" FUNEOS_VERSION="$pin" \
        FUNEOS_BUILD_UTC="$putc" SOURCE_DATE_EPOCH="$putc" player/build.sh "$board_arch") > "$log" 2>&1 8>&- 9>&- ||
        die "the helpers build failed, log $log"
    (
        local p r t all=() keep=() miss=() differ=() other=() tl=() img=() skip=("${excl[@]}" etc/funeos/build)
        ht=$(mktemp -d "$a/work/out/.pl-helpers.XXXXXX")
        trap 'mountpoint -q "$ht/iso" && sudo -n umount "$ht/iso"; mountpoint -q "$ht/iso" || rm -rf "${ht:?}"' EXIT
        mkdir "$ht/iso"
        sudo -n mount -t iso9660 -o loop,ro,nodev,nosuid,noexec "$pinf" "$ht/iso" || die "$pinf does not mount"
        (cd "$a" && env -i "${cenv[@]}" FUNEOS_WORK="$a/work" FUNEOS_PLAYER_OUT="$hout" FUNEOS_VERSION="$pin" \
            FUNEOS_BUILD_UTC="$putc" SOURCE_DATE_EPOCH="$putc" bash -c 'set -euo pipefail
                . "$0" imglist > /dev/null
                dir=$1
                : > "$1/tools"
                ((${#tools[@]} == 0)) || printf "%s\n" "${tools[@]}" > "$1/tools"
                player_files
                walk "$2/ota_v0" rootfs.squashfs "$1/rootfs.squashfs"' "$a/build/$board/fw.sh" "$ht" "$ht/iso") \
            >> "$log" 2>&1 8>&- 9>&- || die "the player_files of $a or the walk of $pinf failed, log $log"
        sudo -n umount "$ht/iso"
        mapfile -t tl < "$ht/tools"
        ((${#tl[@]})) || die "no tools line in $a/build/$board/image.conf"
        for p in "${tl[@]}"; do
            [[ " ${skip[*]} " == *" usr/bin/$p "* ]] || img+=("usr/bin/$p")
        done
        mapfile -t all < <(cd "$ht/gen" && find . ! -type d -printf '%y %P\n' | LC_ALL=C sort)
        for p in "${all[@]}"; do
            [[ ${p%% *} == f ]] || die "${p#* } of player_files is not a regular file"
            p=${p#* }
            [[ " ${skip[*]} ${img[*]} " == *" $p "* ]] || keep+=("$p")
        done
        ((${#keep[@]})) || die "player_files wrote no file into $ht/gen"
        unsquashfs -q -d "$ht/rn" "$ht/rootfs.squashfs" "${keep[@]}" > /dev/null 2>&1 || true
        for p in "${keep[@]}"; do
            if [[ ! -f $ht/rn/$p || -L $ht/rn/$p ]]; then
                miss+=("$p")
            elif ! cmp -s "$ht/gen/$p" "$ht/rn/$p"; then
                differ+=("$p")
            fi
        done
        ((${#miss[@]} == 0)) || die "no file in the rootfs of $pinf for ${miss[*]}"
        for p in "${differ[@]}"; do
            [[ $p == etc/funeos/formats ]] || { other+=("$p"); continue; }
            r=$(awk 'FILENAME == ARGV[1] {if (!($1 in w)) o[++n] = $1; w[$1] = $2; next}
                !($1 in w) && !($1 in g) {o[++n] = $1}
                {g[$1] = $2}
                END {for (i = 1; i <= n; i++) {k = o[i]; x = (k in w) ? k " " w[k] : "no " k; y = (k in g) ? g[k] : "no " k
                    if (!(k in w) || !(k in g) || w[k] != g[k]) print x ", the build has " y}}' "$ht/rn/$p" "$ht/gen/$p")
            while read -r t; do
                echo "pl-sign: $p of $a is not $pin's: $t" >&2
            done <<< "${r:-the same rows in other bytes}"
        done
        ((${#other[@]} == 0)) || die "not byte equal to the rootfs of $pinf: ${other[*]} (content)"
        ((${#differ[@]} == 0)) || exit 1
        echo "pl-sign: helpers check: the ${#keep[@]} files of $a's player_files byte equal to the rootfs of $pin," \
            "the package's ${excl[*]}, etc/funeos/build and the image's tools ${img[*]} not compared" >&2
    ) || die "the helpers check refuses $board: it wants every file of $a's player_files but the package's files and" \
        "the image's tools byte equal to the rootfs of $pin"
}
pin_file() {
    local id src
    [[ -n ${FUNEOS_SIGN_PIN_DIR:-} ]] || die "set FUNEOS_SIGN_PIN_DIR to the dir that holds the signed $pin $name"
    src=$FUNEOS_SIGN_PIN_DIR/$name
    [[ -f $src && ! -L $src ]] || die "no $src, want the signed $pin $name as a regular file"
    mkdir -p "$a/work/out"
    pd=$(mktemp -d "$a/work/out/.pl-pin.XXXXXX")
    pinf=$pd/$name
    cp --no-preserve=all "$src" "$pinf"
    id=$(python3 "${st[@]}" id --image "$pinf") || die "no funeos.id in $src"
    idf() { awk -v k="$1" '$1 == k {print $2}' <<< "$id"; }
    [[ $(idf board) == "$board" && $(idf version) == "$pin" && $(idf seq) == "$pseq" && $(idf build) =~ ^[0-9a-f]{32}$ ]] ||
        die "$src funeos.id names $(idf board) $(idf version) seq $(idf seq) build $(idf build), not $board $pin seq $pseq"
    pinb=$(idf build)
}
if [[ $mode == helpers ]]; then
    hrev=$(field "$a" rev)
    [[ $hrev =~ ^[0-9a-f]{40}$ ]] && git -C "$gitdir" cat-file -e "$hrev^{commit}" 2> /dev/null ||
        die "$a/.funeos-release names no rev of $gitdir (FUNEOS_SIGN_GIT)"
    traits "$hrev"
    pin_tree "$hrev" "$hrev"
    pin_file
    helpers
    echo "pl-sign: $board $a (rev $hrev, version $(field "$a" version)) builds the files of $pin" \
        "but the package's files and the image's tools"
    exit 0
fi
signer_paths signed-player.txt
if [[ -n ${FUNEOS_SIGN_REVIEW:-} ]]; then
    inscratch "$review" || die "FUNEOS_SIGN_REVIEW $review is not under fw-sign-test.sh's scratch dir $scratch/fwsign.*"
    review=$(realpath -m "$review")
fi
[[ $tag =~ ^v[0-9]+\.[0-9]+\.([1-9][0-9]*|[0-9]+\.[0-9]+)$ ]] ||
    die "$tag is not an exact player update tag vX.Y.Z with Z above 0 or a hotfix vX.Y.Z.N"
resign=${FUNEOS_SIGN_RESIGN:-}
[[ -z $resign || $resign =~ ^[0-9a-f]{64}$ ]] || die "FUNEOS_SIGN_RESIGN $resign is not a .sig sha256"
seq=$("$repo/build/sign/fwseq.sh" "$tag")
[[ $seq != 0 ]] || die "$tag gives no seq"
((pseq < seq)) || die "$pin seq $pseq is not below the $tag seq $seq"
iline=$((seq / 1000000))
((pseq / 1000000 == iline)) || die "$pin is not of the $tag image line $iline"
mirrors
traits "$tagrev"
pin_tree "$tagrev" "$tag"
elf=$a/$board_outdir/$board_arch/funeos
[[ -f $elf && -f $b/$board_outdir/$board_arch/funeos ]] ||
    die "no $board_outdir/$board_arch/funeos in both mirrors, run build/release/release-build.sh --player"
es=$(sha "$elf")
[[ $es == "$(sha "$b/$board_outdir/$board_arch/funeos")" ]] ||
    die "the mirrors' players differ: $es and $(sha "$b/$board_outdir/$board_arch/funeos")"
cls=$(python3 "$repo/player/sig/keys.py" --trust "$a/build/sign" "$elf") || die "keys.py --trust refuses $elf"
[[ $cls == release ]] || die "$elf is a $cls build, want release"
[[ -f $a/$board_outdir/trust && $(< "$a/$board_outdir/trust") == "$cls" ]] ||
    die "$elf is a $cls build, $a/$board_outdir/trust says $(cat "$a/$board_outdir/trust" 2> /dev/null || echo nothing)"
imagesh hooks_check "$elf" "$elf" || die "$elf fails hooks_check"
ver=$(imagesh tag_of "$elf")
[[ $ver == "$tag" ]] || die "$elf carries the FUNEOS_VERSION tags ${ver//$'\n'/ }, want $tag alone"
plslot=$a/$board_outdir/host/funeos-plslot
[[ -x $plslot ]] || die "no $plslot, run build/release/release-build.sh --player"
pin_file
sl=${ledger%/*}/signed.txt
[[ -f $sl ]] || die "no $sl, the image ledger that holds $pin"
ledger_hold signed.txt
ssum=$(backup_host "sha256sum < '${host#*:}/signed.txt'" < /dev/null) && [[ ${ssum:0:64} == "$(sha "$sl")" ]] ||
    die "$sl is not its backup host copy $host/signed.txt; compare them and copy the one that holds every signing over the other"
! awk -v t="$tag" '$1 == t {f = 1} END {exit !f}' "$sl" || die "$sl names $tag: it is an image tag"
ntag=$(awk -v b="$board" -v l="$iline" '$2 == b && $3 ~ /^[0-9]+$/ && int($3 / 1000000) == l && $3 + 0 >= s {s = $3 + 0; t = $1}
    END {print t}' "$sl")
[[ $ntag == "$pin" ]] || die "$pin is not the newest $board image of line $iline in $sl, ${ntag:-none} is"
pline=$(awk -v t="$pin" -v b="$board" '$1 == t && $2 == b' "$sl" | tail -n 1)
[[ $(awk '{print NF, $3}' <<< "$pline") == "8 $pseq" && $(awk '{print $7}' <<< "$pline") == "$(sha "$pinf")" ]] ||
    die "$pinf (sha256 $(sha "$pinf")) is not the release file of the newest $pin $board line in $sl"
[[ -r $key ]] || die "no key $key"
keytables
keytables "$gitdir" "$pinrev" "$pin"
read -r kid point < <(python3 "${st[@]}" pub --key "$key")
[[ -f $a/build/sign/fw-keys/$kid.pub && $(cat "$a/build/sign/fw-keys/$kid.pub") == "$point" ]] ||
    die "the key $kid is not in $a/build/sign/fw-keys"
key_row firmware
held=$a/work/out/.pl-sign-held/$tag-$board
checks() {
    local n
    env -i "${cenv[@]}" "$plslot" check "$1/$pname" --board "$board" --pin "$pinb" > "$1/check" &&
        [[ $(head -n 1 "$1/check") == "ok "* ]] ||
        die "$plslot check refuses $1/$pname: $(head -n 1 "$1/check")"
    python3 "${st[@]}" plstrip --file "$1/$pname" --elf "$1/strip.elf" --notes "$1/strip.notes" > /dev/null
    [[ $(sha "$1/strip.elf") == "$es" ]] && cmp -s "$1/strip.notes" "$1/notes" ||
        die "plstrip of $1/$pname does not give back the ELF $es and $1/notes"
    n=$(stat -c %s "$1/$pname.sig")
    cmp -s -i "$(($(stat -c %s "$1/$pname") - 12 - n)):0" -n "$n" "$1/$pname" "$1/$pname.sig" ||
        die "$1/$pname.sig is not the statement in $1/$pname"
    cmp -s "$1/$pname.sha256" <(printf '%s  %s\n' "$(sha "$1/$pname")" "$pname") ||
        die "$1/$pname.sha256 is not the sum of $1/$pname"
    rm -f "$1/check" "$1/strip.elf" "$1/strip.notes"
}
sums() {
    printf '%s  %s\n%s  %s.sig\nelf %s\npin %s %s\nkey %s\nrev %s\nseq %s\n' "$(sha "$1/$pname")" "$pname" \
        "$(sha "$1/$pname.sig")" "$pname" "$es" "$pin" "$pinb" "$kid" "$(field "$a" rev)" "$seq"
}
publish() {
    mkdir -p "$review/$tag" "$a/work/out/release" "$b/work/out/release"
    cp "$held/notes.txt" "$review/$tag/notes.txt"
    tee "$review/$tag/sums-$board-player.txt" < "$held/sums"
    cp "$held/$pname" "$held/$pname.sig" "$held/$pname.sha256" "$b/work/out/release/"
    cp "$held/$pname" "$held/$pname.sig" "$held/$pname.sha256" "$a/work/out/release/"
    rm -rf "${held:?}"
    echo "pl-sign: $a/work/out/release/$pname $a/work/out/release/$pname.sig"
}
ledger_open 11
((!firstsig)) || ! compgen -G "$review/*/sums-*-player.txt" > /dev/null ||
    die "no $ledger and no backup host copy, but $review holds sums-<board>-player.txt files: a package was signed; restore the ledger here and on the backup host from a backup"
if [[ -f $ledger ]]; then
    lt=$(awk -v t="$tag" -v b="$board" '$1 == t && $2 == b' "$ledger" | tail -n 1)
    if [[ -n $lt && -z $resign ]]; then
        [[ -f $held/$pname && -f $held/$pname.sig && -f $held/notes && -f $held/notes.txt && -f $held/sums &&
            $(sha "$held/$pname.sig") == "$(awk '{print $5}' <<< "$lt")" &&
            $(sha "$held/$pname") == "$(awk '{print $7}' <<< "$lt")" ]] ||
            die "$tag is already signed for $board in $ledger"
        checks "$held"
        cmp -s "$held/sums" <(sums "$held") || die "the held $held/sums is not the record of $held/$pname.sig"
        echo "pl-sign: $tag $board is in $ledger and its backup host copy, finishing from $held" >&2
        publish
        exit 0
    fi
    [[ -z $resign || -z $lt || ! -f $held/$pname.sig || $(sha "$held/$pname.sig") != "$(awk '{print $5}' <<< "$lt")" ]] ||
        die "$held holds the $tag $board signing $ledger ends with: run again without FUNEOS_SIGN_RESIGN to finish it"
    last=$(awk -v b="$board" '$2 == b' "$ledger" | tail -n 1)
    [[ -z $resign || (-n $lt && $lt == "$last" && $(awk '{print $5}' <<< "$lt") == "$resign") ]] ||
        die "FUNEOS_SIGN_RESIGN $resign is not the .sig sha256 of the last $board signing in $ledger, a $tag one"
    if [[ -n $last ]]; then
        ltag=$(awk '{print $1}' <<< "$last")
        lseq=$(awk '{print $3}' <<< "$last")
        [[ $lseq =~ ^[0-9]+$ && $("$repo/build/sign/fwseq.sh" "$ltag") == "$lseq" ]] || die "bad $board line in $ledger"
        ((seq > lseq)) || [[ -n $resign && $seq == "$lseq" ]] ||
            die "seq $seq is not above the last signed $board player seq $lseq"
    fi
    ledger_newest 4 6
fi
if [[ $tag =~ ^((v[0-9]+\.[0-9]+)\.([0-9]+))\.[0-9]+$ ]]; then
    hb=${BASH_REMATCH[1]} hl=${BASH_REMATCH[2]} hz=${BASH_REMATCH[3]} lp=
    [[ ! -f $ledger ]] || lp=$(awk -v b="$board" '$2 == b {t = $1} END {print t}' "$ledger")
    lb=$lp
    [[ ! $lp =~ ^(v[0-9]+\.[0-9]+\.[0-9]+)\.[0-9]+$ ]] || lb=${BASH_REMATCH[1]}
    if ((hz > 0)); then
        [[ $lb == "$hb" ]] ||
            die "$tag is a hotfix of $hb, and the last $board package of $ledger is ${lp:-none}, not $hb or a hotfix of it"
    else
        [[ $lp != "$hl".* || $lb == "$hb" ]] ||
            die "$tag is a hotfix of the image $hb, and $ledger holds the $board player update $lp of its line"
        [[ $pin == "$hb" || $pin == "$hb".* ]] ||
            die "$tag is a hotfix of the image $hb, and its pin $pin is neither $hb nor a hotfix of it"
    fi
fi
[[ -z $resign || -f $ledger ]] || die "FUNEOS_SIGN_RESIGN is set and there is no $ledger"
[[ ! -e $held ]] || die "$held is left from a signing of $tag $board that $ledger does not hold; read it, then remove it"
mkdir -p "${held%/*}"
w=$(mktemp -d "$a/work/out/.pl-sign.XXXXXX")
helpers
python3 "${st[@]}" plnotes --changes "$a/build/release/changes.txt" --pin "$pin" --version "$tag" --out "$w/notes"
awk -v t="$tag" '$1 == t' "$w/notes" > "$w/notes.txt"
[[ ! -e $review/$tag/notes.txt ]] || cmp -s "$review/$tag/notes.txt" "$w/notes.txt" ||
    die "$review/$tag/notes.txt is not the $tag lines of build/release/changes.txt; read it"
python3 "${st[@]}" plsign --key "$key" --board "$board" --version "$tag" --seq "$seq" --pin "$pinb" --pinver "$pin" \
    --elf "$elf" --notes "$w/notes" --out "$w/$pname.sig"
python3 "${st[@]}" plembed --elf "$elf" --statement "$w/$pname.sig" --notes "$w/notes" --out "$w/$pname"
printf '%s  %s\n' "$(sha "$w/$pname")" "$pname" > "$w/$pname.sha256"
checks "$w"
lt="$tag $board $seq $kid $(sha "$w/$pname.sig") $kt $(sha "$w/$pname") $es - $pin $pinb"
sums "$w" > "$w/sums"
rc=0
ledger_add "$lt" || rc=$?
((rc != 1 && rc != 3)) || die "$(ledger_why "$rc")"
mv "$w" "$held"
w=''
((rc == 0)) || die "$(ledger_why "$rc"): $(ledger_again)${resign:+ without FUNEOS_SIGN_RESIGN}, it finishes from the package held in $held"
publish
