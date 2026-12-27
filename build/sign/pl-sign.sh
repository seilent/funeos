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
. "$repo/build/lib/identity.sh"
. "$repo/build/lib/lfmkeys.sh"
[[ -z ${FUNEOS_LASTFM_PROPS:-} ]] || die "FUNEOS_LASTFM_PROPS is for dev builds only"
mode=sign
if [[ ${1:-} == --helpers ]]; then
    [[ $# == 4 ]] || usage
    mode=helpers tag='' board=$2 pin=$3 a=$(cd "$4" && pwd -P)
else
    [[ $# == 5 ]] || usage
    tag=$1 board=$2 pin=$3 a=$(cd "$4" && pwd -P) b=$(cd "$5" && pwd -P)
fi
traits() {
    local bk bf n v
    mkdir -p "$a/work/out"
    td=$(mktemp -d "$a/work/out/.pl-traits.XXXXXX")
    local -x FUNEOS_PLAYER_OUT=$td/player/out
    git -C "$gitdir" archive "$1" player build/lib | tar -x -C "$td" || die "no player/ and build/lib/ in git archive $1 of $gitdir"
    . "$td/player/dev/boards.sh"
    board_facts "$board" 2> /dev/null && "$td/build/lib/facts.sh" "$board" >&2 && kind_file "$td" "$board" &&
        name=$kf_name kind=$kf_kind && [[ -n $name && $kind =~ ^(V1Ota|A105Ab|Sidecar)$ ]] &&
        [[ $("$td/build/lib/trait.sh" "$board" kPlayerPkg) == 1 ]] &&
        pname=$("$td/build/lib/trait.sh" "$board" kPlayerFile) && [[ -n $pname ]] ||
        die "board $board, want a V1Ota, A105Ab or Sidecar board of player/board/boards.txt at $1 with a player package file"
    [[ $board_image =~ ^build/[a-z0-9]+$ ]] || die "board $board has the image dir $board_image at $1, want build/<dir>"
    bf=$(board_factspath) && [[ -f $bf ]] || die "board $board at $1 has no board.facts"
    if grep -q '^kBackend=' "$bf"; then
        bk=$("$td/build/lib/trait.sh" "$board" kBackend) || die "trait.sh reads no kBackend from $bf at $1"
    else
        bk=-
    fi
    uk=$("$td/build/lib/trait.sh" "$board" kUpdateKind) || die "board $board at $1 has no kUpdateKind"
    gl=0 glrows= glload= excl=(usr/bin/funeos) gldir=$board_arch
    [[ $board_arch != a32 ]] || gldir=a32g
    if [[ $bk == Gl ]]; then
        gl=1 excl+=(usr/bin/funeos-gl)
        for n in kGlId kGlVersion kGlLibDir kGlLoader; do
            v=$("$td/build/lib/trait.sh" "$board" "$n") || die "board $board at $1 has no $n"
            glrows+="$n $v"$'\n'
            [[ $n != kGlLoader ]] || glload=$v
        done
    fi
    rm -rf "${td:?}"
    td=''
}
[[ $pin =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] || die "$pin is not an exact tag vX.Y.Z or vX.Y.Z.N"
pseq=$("$repo/build/sign/fwseq.sh" "$pin")
[[ $pseq != 0 ]] || die "$pin gives no seq"
pinrev=$(kind_board_rev "$gitdir" "$board" "$pin") || die "no refs/board/$board/$pin and no tag $pin in $gitdir (FUNEOS_SIGN_GIT)"
st=("$repo/build/sign/fwstate.py")
allowf=$repo/build/sign/helpers-allow.txt
writersf=$repo/build/sign/writers.txt
sha() { sha256sum < "$1" | cut -c1-64; }
pd='' w='' td='' ssys='' rec='' pr='' elf='' hf=''
wr=() wl=()
trap 'rm -rf ${pd:+"$pd"} ${w:+"$w"} ${td:+"$td"} ${sc_dir:+"$sc_dir"}' EXIT
cenv=(PATH="$PATH" HOME="$HOME")
for v in LANG LC_ALL CCACHE_DIR FUNEOS_CACHE FUNEOS_PODMAN_ROOT; do
    [[ -z ${!v:-} ]] || cenv+=("$v=${!v}")
done
imagesh() {
    local l=image.sh
    [[ $kind != Sidecar ]] || sidecar_reader "$board" "the $board image"
    [[ $kind != Sidecar || $sr_part != ubi ]] || l=identity.sh
    env -i "${cenv[@]}" b="$board" repo="$a" recipe="$a/$board_image/image.conf" idlib="$l" bash -c 'set -euo pipefail
        die() { echo "pl-sign: $*" >&2; exit 1; }
        . "$repo/build/lib/$idlib"
        "$@"' imagesh "$@"
}
pin_tree() {
    local outs bad
    outs=$(grep -o '\${FUNEOS_[A-Z]*_OUT:-\$repo/player/[a-z0-9]*' "$a/build/lib/image.sh" | sed 's|.*/||' | LC_ALL=C sort -u) &&
        outs=$(grep -vx out <<< "$outs") || die "no FUNEOS_*_OUT default under player/ but player/out in $a/build/lib/image.sh"
    outs=${outs//$'\n'/ }
    bad=$(git -C "$gitdir" diff --no-renames --name-only "$pinrev" "$1" | awk -v x="$outs" '
        BEGIN {n = split(x, d, " ")}
        {ok = $0 == "build/release/changes.txt" || $0 == "build/release/kinds.txt" || index($0, "player/") == 1
            for (i = 1; i <= n; i++) if (index($0, "player/" d[i] "/") == 1) ok = 0}
        !ok') || die "git diff $pin $2 failed in $gitdir"
    [[ -z $bad ]] ||
        die "git diff $pin $2 names paths outside player/, build/release/changes.txt and build/release/kinds.txt" \
            "or under player/{${outs// /,}}/: $(echo $bad)"
}
podman_root() {
    [[ -n ${FUNEOS_PODMAN_ROOT:-} ]] || die "set FUNEOS_PODMAN_ROOT to mirror A's podman root"
    pr=$(realpath -e "$FUNEOS_PODMAN_ROOT") && [[ -d $pr ]] || die "FUNEOS_PODMAN_ROOT $FUNEOS_PODMAN_ROOT is no dir"
    [[ $pr == "$FUNEOS_PODMAN_ROOT" && $pr != / ]] ||
        die "FUNEOS_PODMAN_ROOT $FUNEOS_PODMAN_ROOT is / or not its realpath $pr"
}
podman_image() {
    (cd "$a" && env -i "${cenv[@]}" BOARD="$board" FUNEOS_WORK="$a/work" bash -c 'set -euo pipefail
        . "$0" imglist > /dev/null
        echo "$image"
        [[ $fs != squashfs && $fs != ubifs ]] || "${pm[@]}" image exists "$image"
        [[ $fs != ubifs ]] || "${pm[@]}" image inspect --format "{{.Id}}" "$image"' "$a/$board_image/fw.sh" 2>> "$1" \
        8>&- 9>&-)
}
helpers() {
    local hout=$a/player/out-helpers log=$a/pl-helpers-$board.log putc gen=gen what=player_files types="a regular file" ok=f
    local inlog=$a/pl-helpers-$board.inputs.log rfs= pimg new l c r sl conf sw= nonet=() ns=() nohome=() sd=() lk=() wrote=()
    local hver hr hpick=1 km
    local -A sk=() alw=()
    [[ $kind == V1Ota ]] || gen=stage what=stage_rootfs types="a file or a link" ok="f l"
    putc=$(git -C "$gitdir" log -1 --format=%ct "$pinrev") && [[ $putc =~ ^[0-9]+$ ]] ||
        die "no commit time for $pin in $gitdir"
    [[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to the mirror's own cache"
    [[ -d $FUNEOS_CACHE && $(realpath -e "$FUNEOS_CACHE") == "$FUNEOS_CACHE" ]] ||
        die "FUNEOS_CACHE $FUNEOS_CACHE is no dir or not its realpath"
    [[ $a/ != "${FUNEOS_CACHE%/}"/* && $FUNEOS_CACHE/ != "$a"/* ]] || die "FUNEOS_CACHE $FUNEOS_CACHE holds or sits in $a"
    hver=$(field "$a" version) || die "$a/.funeos-release names no version"
    if [[ $mode == helpers ]]; then
        [[ $hver =~ ^[A-Za-z0-9._+-]+$ ]] || die "$a/.funeos-release names no version token"
        if hr=$(kind_board_rev "$gitdir" "$board" "$hver"); then
            [[ $hr == "$hrev" ]] || die "$a/.funeos-release names $hver, which is $hr in $gitdir, not the mirror's rev $hrev"
        else
            hpick=0
            echo "pl-sign: helpers check: $hver names no ref in $gitdir, so no row of $allowf applies" >&2
        fi
    else
        [[ $hver =~ ^v[0-9]+\.[0-9]+\.([1-9][0-9]*|[0-9]+\.[0-9]+)$ ]] || die "$a/.funeos-release names no tag version"
    fi
    allow_read
    if [[ $kind != V1Ota ]]; then
        [[ $mode == helpers || -n ${es:-} && ($gl == 0 || -n ${gs:-}) ]] ||
            die "the $board helpers check runs only after both mirrors' players and GL helpers compare equal"
        podman_root
        rec=$a/pl-helpers-$board.writes
        nonet=(http_proxy=http://127.0.0.1:9 https_proxy=http://127.0.0.1:9 HTTP_PROXY=http://127.0.0.1:9
            HTTPS_PROXY=http://127.0.0.1:9 ALL_PROXY=http://127.0.0.1:9 all_proxy=http://127.0.0.1:9)
        ns=(unshare --user --map-current-user --net)
        "${ns[@]}" true || die "unshare --user --map-current-user --net refuses on this host"
        conf=$repo/$board_image/image.conf
        sl=$(awk '$1 == "stock" {$1 = ""; print substr($0, 2)}' "$conf") && [[ -n $sl && $sl != *$'\n'* ]] ||
            die "$conf has no one stock line"
        read -r -a sd <<< "$sl"
        for c in "${sd[@]}"; do
            [[ ${c%%/*} =~ ^[a-z0-9][a-z0-9._-]*$ ]] || die "the stock path $c of $conf starts with no plain dir name"
            sk[${c%%/*}]=1
        done
        sl=$(git -C "$gitdir" cat-file blob "$1:$board_image/image.conf" |
            awk '$1 == "stock" {$1 = ""; print substr($0, 2)}') && [[ $sl != *$'\n'* ]] ||
            die "no $board_image/image.conf with at most one stock line at $1 in $gitdir"
        read -r -a sd <<< "$sl"
        for c in "${sd[@]}"; do
            [[ -n ${c%%/*} && -n ${sk[${c%%/*}]:-} ]] ||
                die "$board_image/image.conf at $1 names the stock dir ${c%%/*}, the stock line of $conf does not"
        done
        wr=("$a" "$FUNEOS_CACHE")
        km=$(cd "$a" && env -i "${cenv[@]}" BOARD="$board" FUNEOS_WORK="$a/work" bash -c 'set -euo pipefail
            . "$0" imglist > /dev/null
            echo "${km:-}"' "$a/$board_image/fw.sh" 2> /dev/null 8>&- 9>&-) || die "$a/$board_image/fw.sh does not read"
        [[ -z $km ]] || { [[ -d $km && $(realpath -e "$km") == "$km" ]] && wr+=("$km"); } ||
            die "the kernel module dir $km of $board is no dir or not its realpath"
        mapfile -d '' -t lk < <(find "$a/work" -maxdepth 1 -type l -print0)
        wait $! || die "find over $a/work fails"
        if ((${#lk[@]})); then
            [[ -n ${FUNEOS_STOCK_WORK:-} ]] || die "set FUNEOS_STOCK_WORK to the stock dir the work links of $a point into"
            sw=$(realpath -e "$FUNEOS_STOCK_WORK") && [[ -d $sw ]] || die "FUNEOS_STOCK_WORK $FUNEOS_STOCK_WORK is no dir"
        fi
        for conf in "$repo"/build/*/image.conf; do
            sl=$(awk '$1 == "stock" {$1 = ""; print substr($0, 2)}' "$conf") && [[ $sl != *$'\n'* ]] ||
                die "$conf has more than one stock line"
            read -r -a sd <<< "$sl"
            for c in "${sd[@]}"; do
                [[ ${c%%/*} =~ ^[a-z0-9][a-z0-9._-]*$ ]] || die "the stock path $c of $conf starts with no plain dir name"
                sk[${c%%/*}]=1
            done
        done
        for l in "${lk[@]}"; do
            [[ -n ${sk[${l##*/}]:-} ]] || die "the work link $l is not named by a stock line of $repo/build/*/image.conf"
            r=$(realpath -e "$l") || die "the work link $l points nowhere"
            [[ $r != / && -d $r && $r == "$sw/${l##*/}" ]] || die "the work link $l points to $r, not the dir $sw/${l##*/}"
            wl+=("$r")
        done
        l=0
        clog start sudo -n true || die "no line goes into the call log $pd/calls"
        sudo -n true || l=$?
        clog rc "$l" sudo -n true || die "no line goes into the call log $pd/calls"
        ((l == 0)) || die "sudo -n refuses, ${wr[*]} $pr ${wl[*]} are scanned as root"
        : > "$inlog"
        : > "$pd/mark-run"
        wset > "$pd/pset-run" || die "find over ${wr[*]} fails"
        pmset > "$pd/pmset-run" || die "sudo -n find over the podman root $pr fails"
        lset > "$pd/lset-run" || die "sudo -n find over the work link roots ${wl[*]} fails"
        trap '[[ -e $pd/rec-done ]] || writes || echo "pl-sign: the writes record $rec is not whole" >&2
            rm -rf ${pd:+"$pd"} ${w:+"$w"} ${td:+"$td"} ${sc_dir:+"$sc_dir"}' EXIT
        mkdir -m 700 "$pd/home"
        nohome=(HOME="$pd/home" XDG_RUNTIME_DIR="$pd/home" CCACHE_DISABLE=1)
        rset > "$pd/rset" || die "cannot hash what the release reads from $a"
        pimg=$(podman_image "$inlog") ||
            die "no podman image ${pimg:-of $a/$board_image/fw.sh} in $FUNEOS_PODMAN_ROOT"
        find "$FUNEOS_CACHE" -maxdepth 1 -name '*.lock' -type f -size +0 -printf '%p\0' > "$pd/locks" ||
            die "find over $FUNEOS_CACHE fails"
        : > "$pd/mark-inputs"
        wset > "$pd/pset-inputs" || die "find over ${wr[*]} fails"
        lset > "$pd/lset-inputs" || die "sudo -n find over the work link roots ${wl[*]} fails"
        (cd "$a" && "${ns[@]}" env -i "${cenv[@]}" "${nohome[@]}" "${nonet[@]}" BOARD="$board" FUNEOS_WORK="$a/work" \
            bash -c 'set -euo pipefail
            . "$0" imglist > /dev/null
            stage_inputs' "$a/$board_image/fw.sh") >> "$inlog" 2>&1 8>&- 9>&- ||
            die "the stage inputs of $a do not all hold with no network, log $inlog"
        wset > "$pd/pset-inputs-after" || die "find over ${wr[*]} fails"
        lset > "$pd/lset-inputs-after" || die "sudo -n find over the work link roots ${wl[*]} fails"
        wfind -cnewer "$pd/mark-inputs" ! -type d -printf '%p\0' > "$pd/new-inputs" || die "find over ${wr[*]} fails"
        ((${#wl[@]} == 0)) || sfind -cnewer "$pd/mark-inputs" ! -type d -printf '%p\0' >> "$pd/new-inputs" ||
            die "sudo -n find over the work link roots ${wl[*]} fails"
        for c in pset lset; do
            LC_ALL=C comm -z -13 "$pd/$c-inputs" "$pd/$c-inputs-after" >> "$pd/new-inputs" &&
                LC_ALL=C comm -z -23 "$pd/$c-inputs" "$pd/$c-inputs-after" >> "$pd/new-inputs" ||
                die "comm of $pd/$c-inputs and $pd/$c-inputs-after fails"
        done
        while IFS= read -r -d '' l; do
            [[ $l == "$pd"/* || $l == "$inlog" ||
                (${l%/*} == "$FUNEOS_CACHE" && $l == *.lock && -f $l && ! -L $l && ! -s $l) ]] || wrote+=("$l")
        done < "$pd/new-inputs"
        while IFS= read -r -d '' l; do
            [[ -s $l ]] || wrote+=("$l")
        done < "$pd/locks"
        ((${#wrote[@]} == 0)) ||
            die "the stage inputs of $a are not all built, stage_inputs wrote $(printf '%s\n' "${wrote[@]}" | LC_ALL=C sort -u)"
    fi
    rm -rf "${hout:?}${board_outdir#player/out}"
    echo "pl-sign: BOARD=$board player/build.sh $board_arch in $a with the $pin version, seq and time $putc into $hout," \
        "then its player_files, log $log" >&2
    (cd "$a" && "${ns[@]}" env -i "${cenv[@]}" "${nohome[@]}" "${nonet[@]}" BOARD="$board" FUNEOS_PLAYER_OUT="$hout" \
        FUNEOS_VERSION="$pin" \
        FUNEOS_BUILD_UTC="$putc" SOURCE_DATE_EPOCH="$putc" player/build.sh "$board_arch") > "$log" 2>&1 8>&- 9>&- ||
        die "the helpers build failed, log $log"
    if ((gl)); then
        cmp -s "$hout/${board_outdir#player/out/}/$gldir/funeos-gl" "${hf:-$a/$board_outdir/$gldir/funeos-gl}" ||
            die "$a/$board_outdir/$gldir/funeos-gl is not the funeos-gl the helpers build of $a's tree writes"
    fi
    (
        local p r t d ps bs n rh gh only root fmt=0 own= all=() keep=() miss=() differ=() other=() alwd=() tl=() img=() packed=() skip=("${excl[@]}" etc/funeos/build)
        ht=$(mktemp -d "$a/work/out/.pl-helpers.XXXXXX")
        trap '[[ -z $rec ]] || { writes && : > "$pd/rec-done"; } || echo "pl-sign: the writes record $rec is not whole" >&2
            mountpoint -q "$ht/iso" && sudo -n umount "$ht/iso"
            mountpoint -q "$ht/iso" || { find "$ht" -type d ! -perm -700 -exec chmod u+rwx {} \;; rm -rf "${ht:?}"; }' EXIT
        case $kind in
            V1Ota)
                rfs=$ht/rootfs.squashfs
                mkdir "$ht/iso"
                sudo -n mount -t iso9660 -o loop,ro,nodev,nosuid,noexec "$pinf" "$ht/iso" || die "$pinf does not mount"
                (cd "$a" && env -i "${cenv[@]}" BOARD="$board" FUNEOS_WORK="$a/work" FUNEOS_PLAYER_OUT="$hout" \
                    FUNEOS_VERSION="$pin" FUNEOS_BUILD_UTC="$putc" SOURCE_DATE_EPOCH="$putc" bash -c 'set -euo pipefail
                        . "$0" imglist > /dev/null
                        dir=$1
                        : > "$1/tools"
                        ((${#tools[@]} == 0)) || printf "%s\n" "${tools[@]}" > "$1/tools"
                        player_files
                        walk "$2/ota_v0" rootfs.squashfs "$1/rootfs.squashfs"' "$a/$board_image/fw.sh" "$ht" "$ht/iso") \
                    >> "$log" 2>&1 8>&- 9>&- || die "the player_files of $a or the walk of $pinf failed, log $log"
                sudo -n umount "$ht/iso"
                ;;
            A105Ab | Sidecar)
                [[ $(sha "$pd/system.img") == "$ssys" ]] || die "$pd/system.img is not the system entry of $pinf"
                [[ $kind != Sidecar || $sr_part != ubi ]] || ubi_call parts "$pinf" ||
                    die "a file of $pinf beside its rootfs is not stock's: $(tail -n 3 "$pd/ubi.err")"
                rootfs_open "$ht/rn"
                (cd "$a" && env -i "${cenv[@]}" "${nonet[@]}" BOARD="$board" FUNEOS_WORK="$a/work" bash -c 'set -euo pipefail
                    . "$0" imglist > /dev/null
                    ((${#tools[@]} == 0)) || printf "%s\n" "${tools[@]}"' "$a/$board_image/fw.sh") > "$ht/tools" 2>> "$log" ||
                    die "no tools line read from $a/$board_image/fw.sh, log $log"
                while read -r t; do
                    [[ " ${skip[*]} " != *" usr/bin/$t "* && $t != funeos-fatck ]] || continue
                    p=$hout${board_outdir#player/out}/$board_arch/$t
                    [[ -f $p && ! -L $p && -f $ht/rn/usr/bin/$t && ! -L $ht/rn/usr/bin/$t ]] ||
                        die "no $p or no usr/bin/$t in the rootfs of $pinf"
                    if [[ $t == funeos-writer && $uk == NwRec ]]; then
                        cmp -s "$p" "$ht/rn/usr/bin/$t" || writer_listed "$(sha "$ht/rn/usr/bin/$t")"
                    elif [[ $t == funeos-writer ]] && ! cmp -s "$p" "$ht/rn/usr/bin/$t" &&
                        ! { grep -q '^kWriterIface ' "$ht/rn/etc/funeos/formats" &&
                            grep -q '^kWriterIface ' "$hout${board_outdir#player/out}/formats"; }; then
                        die "usr/bin/$t of $a's build is not the one in the rootfs of $pin, which a player package leaves in" \
                            "place, and etc/funeos/formats has no kWriterIface row to compare: it goes out only in a full image"
                    fi
                    rm -f "${p:?}" && install -m 755 "$ht/rn/usr/bin/$t" "$p" || die "usr/bin/$t of $pinf does not copy to $p"
                done < "$ht/tools"
                if [[ $uk == RkRec ]]; then
                    r=usr/libexec/funeos-writer/ramdisk.img t=usr/bin/funeos-rescue
                    p=$hout${board_outdir#player/out}/$board_arch/funeos-rescue
                    [[ -f $p && ! -L $p && -f $ht/rn/$r && ! -L $ht/rn/$r ]] || die "no $p or no $r in the rootfs of $pinf"
                    gzip -dc "$ht/rn/$r" > "$ht/menu.cpio" 2>> "$log" &&
                        [[ $(cpio -t --quiet < "$ht/menu.cpio" 2>> "$log" | grep -cx "$t") == 1 ]] ||
                        die "$r of $pinf holds not one $t, log $log"
                    cpio -i --quiet --to-stdout "$t" < "$ht/menu.cpio" > "$ht/menu.bin" 2>> "$log" && [[ -s $ht/menu.bin ]] ||
                        die "$t of $r of $pinf does not copy out, log $log"
                    d=differs
                    ! cmp -s "$p" "$ht/menu.bin" || d="is the same"
                    rm -f "${p:?}" && install -m 755 "$ht/menu.bin" "$p" || die "$t of $r of $pinf does not copy to $p"
                    rm -f "$ht/menu.bin"
                    packed+=("$ht/menu.cpio")
                    echo "pl-sign: helpers check: $t of $a $d and is not compared, the package leaves the one of $pin in" \
                        "its $r" >&2
                fi
                mapfile -t tl < "$ht/tools"
                (cd "$a" && env -i "${cenv[@]}" "${nonet[@]}" BOARD="$board" FUNEOS_WORK="$a/work" FUNEOS_PLAYER_OUT="$hout" \
                    FUNEOS_VERSION="$pin" FUNEOS_BUILD_UTC="$putc" SOURCE_DATE_EPOCH="$putc" bash -c 'set -euo pipefail
                        . "$0" imglist > /dev/null
                        dir=$1 out=$1/out
                        stage_rootfs' "$a/$board_image/fw.sh" "$ht") \
                    >> "$log" 2>&1 8>&- 9>&- || die "the stage_rootfs of $a failed, log $log"
                rset > "$pd/rset-after" || die "cannot hash what the release reads from $a"
                new=$({ diff "$pd/rset" "$pd/rset-after" || true; } | sed -n 's/^[<>] [^ ]*  //p' | LC_ALL=C sort -u)
                [[ -z $new ]] || die "the helpers run changed what the release reads from $a: $(echo $new)"
                [[ $(sha "$pd/system.img") == "$ssys" ]] || die "$pd/system.img is not the system entry of $pinf"
                rm -rf "${ht:?}/rn"
                [[ ! -e $ht/rn && ! -L $ht/rn ]] || die "$ht/rn is not removed"
                rootfs_open "$ht/rn"
                ;;
            *) die "update kind $kind has no helpers check in pl-sign.sh" ;;
        esac
        [[ $kind != V1Ota ]] || mapfile -t tl < "$ht/tools"
        ((${#tl[@]})) || die "no tools line in $a/$board_image/image.conf"
        for p in "${tl[@]}"; do
            [[ $p != funeos-gl ]] || ((gl)) || die "the tools line of $a/$board_image/image.conf names funeos-gl and $board has no Gl backend"
            [[ " ${skip[*]} " == *" usr/bin/$p "* || $p == funeos-fatck ]] || img+=("usr/bin/$p")
        done
        mapfile -t all < <(cd "$ht/$gen" && find . ! -type d -printf '%y %P\n' | LC_ALL=C sort)
        wait $! || die "find over $ht/$gen fails"
        for p in "${all[@]}"; do
            [[ " $ok " == *" ${p%% *} "* ]] || die "${p#* } of $what is not $types"
            p=${p#* }
            [[ " ${skip[*]} ${img[*]} " == *" $p "* ]] || keep+=("$p")
        done
        ((${#keep[@]})) || die "$what wrote no file into $ht/$gen"
        [[ " ${keep[*]} " == *" etc/funeos/formats "* ]] || die "$a's $what writes no etc/funeos/formats to compare"
        if [[ $kind != V1Ota ]]; then
            only=$(LC_ALL=C comm -13 <(printf '%s\n' "${all[@]#* }" | LC_ALL=C sort) \
                <(cd "$ht/rn" && find . ! -type d -printf '%P\n' | LC_ALL=C sort)) || die "the names of $ht/rn do not compare"
            [[ -z $only ]] || echo "pl-sign: helpers check: only the rootfs of $pin has ${only//$'\n'/ }" >&2
        fi
        [[ $kind != V1Ota ]] || unsquashfs -q -d "$ht/rn" "$rfs" "${keep[@]}" > /dev/null 2>&1 || true
        for p in "${keep[@]}"; do
            if [[ -L $ht/$gen/$p ]]; then
                if [[ ! -L $ht/rn/$p && ! -e $ht/rn/$p ]]; then
                    miss+=("$p")
                elif [[ ! -L $ht/rn/$p || $(readlink "$ht/rn/$p") != "$(readlink "$ht/$gen/$p")" ||
                    $(stat -c %a "$ht/rn/$p") != "$(stat -c %a "$ht/$gen/$p")" ]]; then
                    differ+=("$p")
                fi
            elif [[ ! -f $ht/rn/$p || -L $ht/rn/$p ]]; then
                miss+=("$p")
            elif ! cmp -s "$ht/$gen/$p" "$ht/rn/$p"; then
                differ+=("$p")
            elif [[ $kind != V1Ota && $(stat -c %a "$ht/rn/$p") != "$(stat -c %a "$ht/$gen/$p")" ]]; then
                differ+=("$p")
            fi
        done
        ((${#miss[@]} == 0)) || die "no file in the rootfs of $pinf for ${miss[*]}"
        for p in "${differ[@]}"; do
            if [[ $p != etc/funeos/formats ]]; then
                [[ -n ${alw[$p]:-} ]] || { other+=("$p"); continue; }
                read -r ps bs n <<< "${alw[$p]}"
                [[ -f $ht/rn/$p && ! -L $ht/rn/$p && -f $ht/$gen/$p && ! -L $ht/$gen/$p ]] &&
                    [[ $kind == V1Ota || $(stat -c %a "$ht/rn/$p") == "$(stat -c %a "$ht/$gen/$p")" ]] ||
                    die "$p of $a's $what differs from the rootfs of $pin in type or mode, $allowf:$n allows its content only"
                rh=$(sha "$ht/rn/$p") gh=$(sha "$ht/$gen/$p")
                [[ $rh == "$ps" && $gh == "$bs" ]] ||
                    die "$p is sha256 $gh in $a's $what and $rh in the rootfs of $pin, $allowf:$n allows $bs and $ps"
                echo "pl-sign: helpers check: $p of $a's $what is sha256 $gh and the rootfs of $pin $rh, as $allowf:$n lists" >&2
                alwd+=("$p")
                continue
            fi
            root=$ht/rn
            if [[ $kind == V1Ota ]]; then
                root=$ht/whole
                r=0
                unsquashfs -q -n -d "$root" "$rfs" > /dev/null || r=$?
                ((r == 0 || r == 2)) && find "$root" -type d ! -perm -700 -exec chmod u+rwx {} \; ||
                    die "the rootfs of $pinf does not unpack, unsquashfs ends $r"
                unsquashfs -lln "$rfs" | awk '/^-/ {i = index($0, " squashfs-root/"); print $3, substr($0, i + 15)}' |
                    LC_ALL=C sort > "$ht/whole.pin" || die "the rootfs of $pinf does not list"
                find "$root" -type f -printf '%s %P\n' | LC_ALL=C sort > "$ht/whole.got" || die "find over $root fails"
                [[ -s $ht/whole.pin ]] && cmp -s "$ht/whole.pin" "$ht/whole.got" ||
                    die "the rootfs of $pinf unpacks with other files or sizes than it lists"
            fi
            r=0
            t=$(python3 -I "$repo/build/sign/plformats.py" "$ht/rn/$p" "$ht/$gen/$p" "$root" "${packed[@]}") || r=$?
            ((r <= 1)) || die "plformats.py fails on $p of $a"
            while read -r n t; do
                [[ -n $n ]] || continue
                [[ $n == adds ]] && echo "pl-sign: $p of $a adds $t" >&2 || echo "pl-sign: $p of $a is not $pin's: $t" >&2
            done <<< "$t"
            ((r)) || fmt=1
        done
        ((${#other[@]} == 0)) || die "not byte equal to the rootfs of $pinf: ${other[*]} (content)"
        for p in "${!alw[@]}"; do
            [[ " ${alwd[*]} " == *" $p "* ]] ||
                die "$allowf:${alw[$p]##* } allows $p for $board $pin $hver, and the compare finds no such difference"
        done
        ((${#differ[@]} == ${#alwd[@]} + fmt)) || exit 1
        [[ $kind != Sidecar || $sr_part != ubi ]] ||
            own=", nor UPDATE.TXT but its rootfs md5, the owners and the modes of the directories, by the container image ${pimg//$'\n'/ }"
        [[ $uk != RkRec ]] || own+=", nor usr/bin/funeos-rescue in usr/libexec/funeos-writer/ramdisk.img"
        echo "pl-sign: helpers check: the $((${#keep[@]} - ${#alwd[@]} - fmt)) files of $a's $what byte equal to the rootfs of $pin," \
            "${alwd[*]:+${alwd[*]} at the sha256 pairs $allowf lists, }the package's ${excl[*]}, etc/funeos/build and the image's" \
            "tools ${img[*]} not compared$own${rec:+, its writes in $rec}" >&2
    ) || die "the helpers check refuses $board: it wants every file of $a's $what but the package's files and" \
        "the image's tools byte equal to the rootfs of $pin"
    if [[ -n $rec ]]; then
        [[ -e $pd/rec-done ]] || writes || echo "pl-sign: the writes record $rec is not whole" >&2
        trap 'rm -rf ${pd:+"$pd"} ${w:+"$w"} ${td:+"$td"} ${sc_dir:+"$sc_dir"}' EXIT
    fi
}
rootfs_open() {
    rootfs_unpack "$pd/system.img" "$1"
    find "$1" -type d ! -perm -700 -exec chmod u+rwx {} \; || die "the dirs of the rootfs of $pinf do not open"
}
rootfs_unpack() {
    local dbg tops rc=0 c
    if [[ $kind == A105Ab ]]; then
        unsquashfs -q -n -d "$2" "$1" > /dev/null || die "the rootfs of $pinf does not unpack"
        return 0
    fi
    mkdir "$2" || die "cannot make $2"
    if [[ $sr_part == rootfs ]]; then
        tar -xpzf "$1" -C "$2" || die "the rootfs of $pinf does not unpack"
        return 0
    fi
    if [[ $sr_part == ubi ]]; then
        ubi_call tree "$1" "$2" || die "the rootfs of $pinf does not unpack: $(tail -n 3 "$pd/ubi.err")"
        return 0
    fi
    dbg=$(ext4_debugfs "$a") || exit 1
    tops=$("$dbg" -R "ls -p /" "$1" 2> "$1.err" | awk -F/ '
        NF >= 7 && $2 != 0 && $6 != "" && $6 != "." && $6 != ".." && $6 != "lost+found" {
            if ($6 !~ /^[A-Za-z0-9._][A-Za-z0-9._+-]*$/) exit 1
            printf " /%s", $6}') && [[ -n $tops && -z $(grep -v '^debugfs ' "$1.err") ]] ||
        die "the rootfs of $pinf does not list"
    c=(env -i "${cenv[@]}" /usr/bin/podman --root "$pr/user" --runroot "$pr/user-run" unshare "$dbg" -R "rdump$tops $2" "$1")
    clog start "${c[@]}" || die "no line goes into the call log $pd/calls"
    "${c[@]}" > /dev/null 2> "$1.err" || rc=$?
    clog rc "$rc" "${c[@]}" || die "no line goes into the call log $pd/calls"
    ((rc == 0)) && [[ -z $(grep -v '^debugfs ' "$1.err") ]] ||
        die "the rootfs of $pinf does not unpack: $(grep -v '^debugfs ' "$1.err" | sed -n 1,3p)"
}
ubi_call() {
    local rc=0 c
    c=(env -i "${cenv[@]}" BOARD="$board" FUNEOS_WORK="$a/work" "$a/$board_image/fw.sh" "$@")
    clog start "${c[@]}" || die "no line goes into the call log $pd/calls"
    "${c[@]}" > "$pd/ubi.err" 2>&1 8>&- 9>&- || rc=$?
    clog rc "$rc" "${c[@]}" || die "no line goes into the call log $pd/calls"
    return "$rc"
}
rset() {
    local f
    if [[ $kind == Sidecar ]] && sidecar_reader "$board" "the $board image" && [[ $sr_part == ubi ]]; then
        find "$a/work/out" -maxdepth 1 -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum || return 1
    fi
    if [[ -d $a/work/out/$board ]]; then
        find "$a/work/out/$board" -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum || return 1
    fi
    for f in "${elf:-$a/$board_outdir/$board_arch/funeos}" "${hf:-$a/$board_outdir/$gldir/funeos-gl}" \
        "$a/$board_outdir/host/funeos-plslot" "$a/$board_outdir/trust" "$a/$board_outdir/formats" \
        "$a/build/release/changes.txt" "$a/build/release/kinds.txt" "$a/.funeos-release" "$pinf" "$pinf.sig"; do
        if [[ -f $f ]]; then
            sha256sum "$f" || return 1
        else
            echo "absent  $f"
        fi
    done
}
wset() {
    wfind -printf '%p\0' | LC_ALL=C sort -z
}
allow_read() {
    local l n=0 bd pv tv p ps bs x
    local -A seen=()
    [[ -f $allowf && ! -L $allowf ]] || die "no $allowf"
    while IFS= read -r l || [[ -n $l ]]; do
        n=$((n + 1))
        bd= pv= tv= p= ps= bs= x=
        read -r bd pv tv p ps bs x <<< "$l"
        [[ -z $x && $l == "$bd $pv $tv $p $ps $bs" && $bd =~ ^[a-z0-9]+$ && $pv =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ &&
            $tv =~ ^v[0-9]+\.[0-9]+\.([1-9][0-9]*|[0-9]+\.[0-9]+)$ &&
            $p =~ ^[A-Za-z0-9_][A-Za-z0-9._+-]*(/[A-Za-z0-9_][A-Za-z0-9._+-]*)*$ && $ps =~ ^[0-9a-f]{64}$ && $bs =~ ^[0-9a-f]{64}$ ]] ||
            die "$allowf:$n is not a row of board, pin tag, tag, path, pin sha256 and build sha256"
        [[ $p != etc/funeos/formats ]] || die "$allowf:$n names etc/funeos/formats, which only its rows decide"
        [[ $ps != "$bs" ]] || die "$allowf:$n gives $p one sha256 on both sides"
        [[ -z ${seen[$bd $pv $tv $p]:-} ]] || die "$allowf:$n names $bd $pv $tv $p again, first at line ${seen[$bd $pv $tv $p]}"
        seen[$bd $pv $tv $p]=$n
        ((hpick == 0)) || [[ $bd != "$board" || $pv != "$pin" || $tv != "$hver" ]] || alw[$p]="$ps $bs $n"
    done < "$allowf"
}
writer_listed() {
    local l n=0 f=0 bd v s x
    [[ -f $writersf && ! -L $writersf ]] || die "no $writersf"
    while IFS= read -r l || [[ -n $l ]]; do
        n=$((n + 1))
        bd= v= s= x=
        read -r bd v s x <<< "$l"
        [[ -z $x && $l == "$bd $v $s" && $bd =~ ^[a-z0-9]+$ && $v =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ &&
            $s =~ ^[0-9a-f]{64}$ ]] || die "$writersf:$n is not a row of board, version and sha256"
        [[ $bd != "$board" || $v != "$pin" || $s != "$1" ]] || f=1
    done < "$writersf"
    ((f)) || die "usr/bin/funeos-writer in the rootfs of $pin is sha256 $1, neither the one $a builds nor a $board $pin row of" \
        "$writersf: it reads the install record this package writes at the next start, so read it, then add its row"
}
clog() {
    { printf '%s' "$1"; shift; printf ' %q' "$@"; echo; } >> "$pd/calls"
}
fguard() {
    local x who=$1
    shift
    for x in "$@"; do
        case $x in
            -exec | -execdir | -ok | -okdir | -delete | -fprint | -fprint0 | -fprintf | -fls)
                die "$who refuses the argument $x"
                ;;
        esac
    done
}
pmfind() {
    rfind 1 "$pr" "$@"
}
pmset() {
    pmfind -printf '%p\0' | LC_ALL=C sort -z
}
wfind() {
    rfind "${#wr[@]}" "${wr[@]}" "$@"
}
sfind() {
    rfind "${#wl[@]}" "${wl[@]}" "$@"
}
rfind() {
    local rc=0 n=$1 c
    shift
    ((n > 0)) || return 1
    c=(sudo -n /usr/bin/find "${@:1:n}" -xdev "${@:n+1}")
    shift "$n"
    fguard "sudo -n find" "$@"
    clog start "${c[@]}" || return 1
    "${c[@]}" || rc=$?
    clog rc "$rc" "${c[@]}" || return 1
    return "$rc"
}
lset() {
    ((${#wl[@]})) || return 0
    sfind -printf '%p\0' | LC_ALL=C sort -z
}
writes() {
    local s
    {
        wfind -cnewer "$pd/mark-run" -printf '%y %p\0' | LC_ALL=C sort -z | tr '\0' '\n' &&
            wset > "$pd/pset-end" || { echo "pl-sign: find over ${wr[*]} fails" >&2; return 1; }
        pmfind -cnewer "$pd/mark-run" -printf '%y %p\0' | LC_ALL=C sort -z | tr '\0' '\n' && pmset > "$pd/pmset-end" ||
            { echo "pl-sign: sudo -n find over the podman root $pr fails" >&2; return 1; }
        { ((${#wl[@]} == 0)) || sfind -cnewer "$pd/mark-run" -printf '%y %p\0' | LC_ALL=C sort -z | tr '\0' '\n'; } &&
            lset > "$pd/lset-end" || { echo "pl-sign: sudo -n find over the work link roots ${wl[*]} fails" >&2; return 1; }
        for s in pset pmset lset; do
            LC_ALL=C comm -z -23 "$pd/$s-run" "$pd/$s-end" | sed -z 's/^/removed /' | tr '\0' '\n' || return 1
        done
        [[ ! -f $pd/calls ]] || cat "$pd/calls" || return 1
    } > "$rec"
}
tree_check() {
    local f m t o p i ents=() shas=() paths=() sums=()
    mapfile -d '' -t ents < <(git -C "$gitdir" -c core.quotePath=false ls-tree -r -z "$1")
    wait $! && ((${#ents[@]})) || die "no git ls-tree $1 in $gitdir"
    for f in "${ents[@]}"; do
        read -r m t o <<< "${f%%$'\t'*}"
        p=${f#*$'\t'}
        [[ ($m == 100644 || $m == 100755) && $t == blob && $p != *$'\n'* ]] || die "$p of $1 is not a file"
        shas+=("$o") paths+=("$p")
    done
    mapfile -t sums < <(printf '%s\n' "${paths[@]/#/$a/}" | git -C "$gitdir" hash-object --no-filters --stdin-paths)
    wait $! && ((${#sums[@]} == ${#paths[@]})) || die "a file of $1 is not in $a"
    for i in "${!paths[@]}"; do
        [[ ${sums[i]} == "${shas[i]}" ]] || die "$a/${paths[i]} is not ${paths[i]} of $1"
    done
}
pin_file() {
    local id src what=funeos.id sb sv sq
    [[ -n ${FUNEOS_SIGN_PIN_DIR:-} ]] || die "set FUNEOS_SIGN_PIN_DIR to the dir that holds the signed $pin $name"
    src=$FUNEOS_SIGN_PIN_DIR/$name
    [[ -f $src && ! -L $src ]] || die "no $src, want the signed $pin $name as a regular file"
    mkdir -p "$a/work/out"
    pd=$(mktemp -d "$a/work/out/.pl-pin.XXXXXX")
    pinf=$pd/$name
    cp --no-preserve=all "$src" "$pinf"
    case $kind in
        V1Ota)
            id=$(python3 "${st[@]}" id --image "$pinf") || die "no funeos.id in $src"
            ;;
        A105Ab | Sidecar)
            [[ -f $src.sig && ! -L $src.sig ]] || die "no $src.sig, want the signed $pin $name.sig as a regular file"
            cp --no-preserve=all "$src.sig" "$pinf.sig"
            python3 "${st[@]}" check --image "$pinf" --statement "$pinf.sig" --board "$board" > /dev/null ||
                die "$src.sig is no $board statement over $src by a key of build/sign/fw-keys"
            read -r _ sb sv sq _ < <(python3 "$repo/build/release/fwlist.py" show "$pinf.sig") ||
                die "$src.sig does not read"
            [[ $sb == "$board" && $sv == "$pin" && $sq == "$pseq" ]] || die "$src.sig names $sb $sv seq $sq, not $board $pin seq $pseq"
            if [[ $kind == Sidecar ]]; then
                sidecar_reader "$board" "$src"
                if [[ $sr_part == ubi ]]; then
                    podman_root
                    podman_image "$pd/image.err" > /dev/null ||
                        die "no podman image of $a/$board_image/fw.sh in $FUNEOS_PODMAN_ROOT: $(sed -n 1,3p "$pd/image.err")"
                fi
                id=$(sidecar_id "$a" "$board" "$pinf" "$pd" "$pd/system.img") || die "no id in the system entry of $src"
            else
                id=$(python3 "${st[@]}" upt-id --image "$pinf" --work "$pd" --system "$pd/system.img") ||
                    die "no system.img id in $src"
            fi
            ssys=$(awk '$1 == "system" {print $2}' <<< "$id")
            [[ $ssys =~ ^[0-9a-f]{64}$ ]] || die "$src system.img names no system entry sha256"
            what=system.img
            ;;
        *) die "update kind $kind has no pin reader in pl-sign.sh" ;;
    esac
    idf() { awk -v k="$1" '$1 == k {print $2}' <<< "$id"; }
    [[ $(idf board) == "$board" && $(idf version) == "$pin" && $(idf seq) == "$pseq" && $(idf build) =~ ^[0-9a-f]{32}$ ]] ||
        die "$src $what names $(idf board) $(idf version) seq $(idf seq) build $(idf build), not $board $pin seq $pseq"
    pinb=$(idf build)
}
if [[ $mode == helpers ]]; then
    hrev=$(field "$a" rev)
    [[ $hrev =~ ^[0-9a-f]{40}$ ]] && git -C "$gitdir" cat-file -e "$hrev^{commit}" 2> /dev/null ||
        die "$a/.funeos-release names no rev of $gitdir (FUNEOS_SIGN_GIT)"
    traits "$hrev"
    pin_tree "$hrev" "$hrev"
    [[ $kind == V1Ota ]] || tree_check "$hrev"
    pin_file
    helpers "$hrev"
    rest="the package's files and the image's tools"
    [[ $uk != RkRec ]] || rest+=" and funeos-rescue in the writer ramdisk"
    echo "pl-sign: $board $a (rev $hrev, version $(field "$a" version)) builds the files of $pin but $rest"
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
tag_kind player
traits "$pinrev"
pgl=$glrows pkind=$kind pexcl=${excl[*]} pdir="$board_image $board_arch"
traits "$tagrev"
[[ $pkind == "$kind" ]] || die "board $board updates by $pkind at $pin and by $kind at $tag"
[[ $pdir == "$board_image $board_arch" ]] || die "board $board has the image dir and arch $pdir at $pin and $board_image $board_arch at $tag"
[[ $pexcl == "${excl[*]}" ]] || die "board $board's package holds $pexcl at $pin and ${excl[*]} at $tag"
pin_tree "$tagrev" "$tag"
[[ $kind == V1Ota ]] || tree_check "$tagrev"
elf=$a/$board_outdir/$board_arch/funeos
[[ -f $elf && -f $b/$board_outdir/$board_arch/funeos ]] ||
    die "no $board_outdir/$board_arch/funeos in both mirrors, run build/release/release-build.sh --player"
sign_copy "$elf" "$a/work/out"
elf=$sc_file
es=$(sha "$elf")
[[ $es == "$(sha "$b/$board_outdir/$board_arch/funeos")" ]] ||
    die "the mirrors' players differ: $es and $(sha "$b/$board_outdir/$board_arch/funeos")"
cls=$(python3 "$repo/player/sig/keys.py" --trust "$a/build/sign" "$elf") || die "keys.py --trust refuses $elf"
[[ $cls == release ]] || die "$elf is a $cls build, want release"
[[ -f $a/$board_outdir/trust && $(< "$a/$board_outdir/trust") == "$cls" ]] ||
    die "$elf is a $cls build, $a/$board_outdir/trust says $(cat "$a/$board_outdir/trust" 2> /dev/null || echo nothing)"
if [[ -f $a/$board_outdir/gen/scrobkey_data.cpp ]]; then
    FUNEOS_LASTFM_NEED=1 lfm_holds "$elf" || die "$elf holds no Last.fm pair"
fi
imagesh hooks_check "$elf" "$elf" || die "$elf fails hooks_check"
devctl_check "$elf" "$elf" 0
if [[ $uk == NwRec ]]; then
    for m in "$a" "$b"; do
        wd=$m/work/$board-fw
        [[ -f $wd/recovery.img ]] &&
            cmp -s "$wd/wrd/usr/bin/funeos-writer" "$m/$board_outdir/$board_arch/funeos-writer" ||
            die "no $wd/recovery.img made of $m's funeos-writer, run BOARD=$board $board_image/fw.sh writer there"
        python3 "$repo/player/tools/addwriter.py" check "$elf" "$wd/recovery.img" >&2 ||
            die "$elf does not carry $wd/recovery.img, sha256 $(sha "$wd/recovery.img")"
    done
fi
ver=$(imagesh tag_of "$elf")
[[ $ver == "$tag" ]] || die "$elf carries the FUNEOS_VERSION tags ${ver//$'\n'/ }, want $tag alone"
gs=
if ((gl)); then
    hf=$a/$board_outdir/$gldir/funeos-gl
    [[ -f $hf && ! -L $hf && -f $b/$board_outdir/$gldir/funeos-gl && ! -L $b/$board_outdir/$gldir/funeos-gl ]] ||
        die "no $board_outdir/$gldir/funeos-gl in both mirrors"
    sign_copy "$hf" "$a/work/out"
    hf=$sc_file
    gs=$(sha "$hf")
    [[ $gs == "$(sha "$b/$board_outdir/$gldir/funeos-gl")" ]] ||
        die "the mirrors' GL helpers differ: $gs and $(sha "$b/$board_outdir/$gldir/funeos-gl")"
    hn=$(stat -c %s "$hf")
    ((hn >= 1 && hn <= 4194304)) || die "$hf is $hn bytes, a package helper holds 1 to 4194304"
    [[ -n ${FUNEOS_CACHE:-} ]] || die "set FUNEOS_CACHE to the mirror's own cache"
    env -i "${cenv[@]}" bash -c 'set -eo pipefail
        . "$1/player/objects.sh"
        repro_check "$1" "$2" "$1/player/out" -- "$3"
        tc_vars "$4"
        r=$2/$tc_name/bin/$tc_host-readelf
        no() { echo "pl-sign: $1" >&2; exit 1; }
        h=$("$r" -h "$3") && d=$("$r" -d "$3") && l=$("$r" -l "$3") || no "$r does not read $3"
        case "$4 $5" in
            "a64 Bgal")
                grep -qE "Machine: +AArch64" <<< "$h" || no "$3 is not an AArch64 ELF"
                grep -q "There is no dynamic section" <<< "$d" || no "$3 has a dynamic section"
                ! grep -q INTERP <<< "$l" || no "$3 has an INTERP header"
                ;;
            "a32 Dl")
                grep -qE "Machine: +ARM$" <<< "$h" || no "$3 is not an ARM ELF"
                grep -q "program interpreter: /lib/ld-linux-armhf\.so\.3\]" <<< "$l" || no "$3 has another INTERP than /lib/ld-linux-armhf.so.3"
                ! grep -qE "\((RPATH|RUNPATH)\)" <<< "$d" || no "$3 has an RPATH or RUNPATH"
                ;;
            *) no "a GL helper of arch $4 with the loader $5 has no check in pl-sign.sh" ;;
        esac' helper \
        "$a" "$FUNEOS_CACHE" "$hf" "$board_arch" "$glload" || die "$hf fails the helper checks"
    for n in kGlId kGlVersion kGlLibDir kGlLoader; do
        pv=$(awk -v n="$n" '$1 == n {sub(/^[^ ]* /, ""); print}' <<< "$pgl")
        tv=$(awk -v n="$n" '$1 == n {sub(/^[^ ]* /, ""); print}' <<< "$glrows")
        [[ $pv == "$tv" ]] || die "the GL row $n is $pv at $pin and $tv at $tag"
        for m in "$a" "$b"; do
            [[ -f $m/$board_outdir/formats ]] || die "no $m/$board_outdir/formats"
            fv=$(awk -v n="$n" '$1 == n {print; exit}' "$m/$board_outdir/formats")
            [[ $fv == "$n $tv" ]] || die "$m/$board_outdir/formats has ${fv:-no $n}, trait.sh at $tag gives $n $tv"
        done
    done
fi
plslot=$a/$board_outdir/host/funeos-plslot
[[ -x $plslot ]] || die "no $plslot, run build/release/release-build.sh --player"
pin_file
sl=${ledger%/*}/signed.txt
[[ -f $sl ]] || die "no $sl, the image ledger that holds $pin"
ledger_hold signed.txt
ssum=$(backup_host "sha256sum < '${host#*:}/signed.txt'" < /dev/null) && [[ ${ssum:0:64} == "$(sha "$sl")" ]] ||
    die "$sl is not its backup host copy $host/signed.txt; compare them and copy the one that holds every signing over the other"
! awk -v t="$tag" '$1 == t {f = 1} END {exit !f}' "$sl" || die "$sl names $tag: it is an image tag"
bl=$(awk -v b="$board" '$2 == b && $1 !~ /^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$/ {print; exit}' "$sl") ||
    die "cannot read $sl"
[[ -z $bl ]] || die "bad $board line in $sl: $bl"
pts=$(awk -v b="$board" -v l="$iline" -v p="$pseq" '$2 == b && $3 ~ /^[0-9]+$/ && int($3 / 1000000) == l &&
    $3 + 0 >= p + 0 {print $1}' "$sl" | LC_ALL=C sort -u) || die "cannot read $sl"
pt=()
[[ -z $pts ]] || mapfile -t pt <<< "$pts"
kind_published "$board" "$gitdir" "$pin" "${pt[@]}"
[[ $kr_pub == *" $pin "* ]] ||
    die "github.com/seilent/funeos carries no tag $pin for $board: a player update pins a published image"
ntag=$(awk -v b="$board" -v l="$iline" -v p="$kr_pub" '$2 == b && $3 ~ /^[0-9]+$/ && int($3 / 1000000) == l &&
    index(p, " " $1 " ") && $3 + 0 >= s {s = $3 + 0; t = $1} END {print t}' "$sl")
[[ $ntag == "$pin" ]] || die "$pin is not the newest published $board image of line $iline in $sl, ${ntag:-none} is"
pline=$(awk -v t="$pin" -v b="$board" '$1 == t && $2 == b' "$sl" | tail -n 1)
kind_form "$kind"
if ((kf_trailer)); then
    [[ $(awk '{print NF, $3}' <<< "$pline") == "8 $pseq" && $(awk '{print $7}' <<< "$pline") == "$(sha "$pinf")" ]] ||
        die "$pinf (sha256 $(sha "$pinf")) is not the release file of the newest $pin $board line in $sl"
else
    [[ $(awk '{print NF, $3}' <<< "$pline") == "$kf_fields $pseq" && $(awk '{print $5}' <<< "$pline") == "$(sha "$pinf.sig")" ]] ||
        die "$pinf.sig (sha256 $(sha "$pinf.sig")) is not the statement of the newest $pin $board line in $sl"
fi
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
    python3 "${st[@]}" plstrip --file "$1/$pname" --elf "$1/strip.elf" --notes "$1/strip.notes" \
        ${gs:+--helper "$1/strip.gl"} > /dev/null
    [[ $(sha "$1/strip.elf") == "$es" ]] && cmp -s "$1/strip.notes" "$1/notes" && [[ -z $gs || $(sha "$1/strip.gl") == "$gs" ]] ||
        die "plstrip of $1/$pname does not give back the ELF $es${gs:+, the helper $gs} and $1/notes"
    n=$(stat -c %s "$1/$pname.sig")
    cmp -s -i "$(($(stat -c %s "$1/$pname") - 12 - n)):0" -n "$n" "$1/$pname" "$1/$pname.sig" ||
        die "$1/$pname.sig is not the statement in $1/$pname"
    cmp -s "$1/$pname.sha256" <(printf '%s  %s\n' "$(sha "$1/$pname")" "$pname") ||
        die "$1/$pname.sha256 is not the sum of $1/$pname"
    rm -f "$1/check" "$1/strip.elf" "$1/strip.notes" "$1/strip.gl"
}
sums() {
    printf '%s  %s\n%s  %s.sig\nelf %s\n' "$(sha "$1/$pname")" "$pname" "$(sha "$1/$pname.sig")" "$pname" "$es"
    [[ -z $gs ]] || printf 'helper %s\n' "$gs"
    printf 'pin %s %s\nkey %s\nrev %s\nseq %s\n' "$pin" "$pinb" "$kid" "$(field "$a" rev)" "$seq"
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
    ledger_order "$lt" "player "
    ledger_newest 4 6
fi
if [[ $tag =~ ^(v[0-9]+\.[0-9]+\.[0-9]+)\.[0-9]+$ ]]; then
    hb=${BASH_REMATCH[1]} lp=
    [[ ! -f $ledger ]] || lp=$(awk '{print $1}' <<< "$lo_high")
    lb=$lp
    [[ ! $lp =~ ^(v[0-9]+\.[0-9]+\.[0-9]+)\.[0-9]+$ ]] || lb=${BASH_REMATCH[1]}
    if [[ -f $ledger ]] && awk -v t="$hb" -v b="$board" '$1 == t && $2 == b {f = 1} END {exit !f}' "$ledger"; then
        [[ $lb == "$hb" ]] ||
            die "$tag is a hotfix of $hb, and the highest $board package of $ledger is ${lp:-none}, not $hb or a hotfix of it"
    elif awk -v t="$hb" -v b="$board" '$1 == t && $2 == b {f = 1} END {exit !f}' "$sl"; then
        hs=$("$repo/build/sign/fwseq.sh" "$hb") up=
        [[ ! -f $ledger ]] || up=$(awk -v b="$board" -v h="$hb." -v s="$hs" '
            $2 == b && $3 + 0 > s && index($1, h) != 1 {t = $1} END {print t}' "$ledger")
        [[ -z $up ]] || die "$tag is a hotfix of the image $hb, and $ledger holds the $board player update $up above it"
        [[ $pin == "$hb" || $pin == "$hb".* ]] ||
            die "$tag is a hotfix of the image $hb, and its pin $pin is neither $hb nor a hotfix of it"
    else
        die "$tag is a hotfix of $hb, which neither $sl nor $ledger signs for $board"
    fi
fi
[[ -z $resign || -f $ledger ]] || die "FUNEOS_SIGN_RESIGN is set and there is no $ledger"
[[ ! -e $held ]] || die "$held is left from a signing of $tag $board that $ledger does not hold; read it, then remove it"
mkdir -p "${held%/*}"
w=$(mktemp -d "$a/work/out/.pl-sign.XXXXXX")
helpers "$tagrev"
python3 "${st[@]}" plnotes --changes "$a/build/release/changes.txt" --pin "$pin" --version "$tag" --out "$w/notes"
awk -v t="$tag" '$1 == t' "$w/notes" > "$w/notes.txt"
[[ ! -e $review/$tag/notes.txt ]] || cmp -s "$review/$tag/notes.txt" "$w/notes.txt" ||
    die "$review/$tag/notes.txt is not the $tag lines of build/release/changes.txt; read it"
hx=()
[[ -z $gs ]] || hx=(--helper "$hf")
pay=("$elf" "$w/notes")
[[ -z $gs ]] || pay+=("$hf")
FUNEOS_LASTFM_NEED=1 lfm_scan "${pay[@]}" || die "the raw Last.fm pair is in the package's files"
python3 "${st[@]}" plsign --key "$key" --board "$board" --version "$tag" --seq "$seq" --pin "$pinb" --pinver "$pin" \
    --elf "$elf" --notes "$w/notes" "${hx[@]}" ${gs:+--gl} --out "$w/$pname.sig"
python3 "${st[@]}" plembed --elf "$elf" --statement "$w/$pname.sig" --notes "$w/notes" "${hx[@]}" --out "$w/$pname"
printf '%s  %s\n' "$(sha "$w/$pname")" "$pname" > "$w/$pname.sha256"
checks "$w"
lt="$tag $board $seq $kid $(sha "$w/$pname.sig") $kt $(sha "$w/$pname") $es ${gs:--} $pin $pinb"
sums "$w" > "$w/sums"
rc=0
ledger_add "$lt" || rc=$?
((rc != 1 && rc != 3)) || die "$(ledger_why "$rc")"
mv "$w" "$held"
w=''
((rc == 0)) || die "$(ledger_why "$rc"): $(ledger_again)${resign:+ without FUNEOS_SIGN_RESIGN}, it finishes from the package held in $held"
publish
