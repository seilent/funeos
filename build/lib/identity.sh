release_keys() {
    [[ $(cat "$1/seq") == 0 ]] && return 0
    [[ -f $1/con && $(cat "$1/con") == 1 ]] && die "release version (seq $(cat "$1/seq")) built with FUNEOS_CON=1"
    [[ -e $1/$arch/funeos-con ]] && die "release version (seq $(cat "$1/seq")) with funeos-con in the player out"
    compgen -G "$repo/build/sign/fw-keys/*.pub" > /dev/null || die "release version (seq $(cat "$1/seq")) with no build/sign/fw-keys key"
    local bins=("$1/$arch/funeos" "$1/$arch/funeos-fwsig")
    [[ " ${tools[*]} " == *" funeos-plslot "* ]] && bins+=("$1/$arch/funeos-plslot")
    [[ " ${tools[*]} " == *" funeos-writer "* ]] && bins+=("$1/$arch/funeos-writer")
    [[ -e $1/$arch/funeos-m500-flash ]] && bins+=("$1/$arch/funeos-m500-flash")
    python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "${bins[@]}" ||
        die "release version (seq $(cat "$1/seq")) with a test key in ${bins[*]##*/}"
}

trust_class() {
    local c
    c=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$1/$arch/funeos") || die "keys.py --trust refuses $1/$arch/funeos"
    [[ -f $1/trust && $(< "$1/trust") == "$c" ]] ||
        die "$1/$arch/funeos is a $c build, $1/trust says $(cat "$1/trust" 2> /dev/null || echo nothing)"
    echo "$c"
}

testkey_mark() {
    local c
    c=$(trust_class "$1") || exit 1
    [[ $c == release ]] && echo 0 || echo 1
}

tag_of() {
    strings -n 8 "$1" | sed -n 's/^FUNEOS_VERSION //p' | LC_ALL=C sort -u
}

version_of() {
    local v
    v=$(tag_of "$1")
    [[ $v =~ ^[A-Za-z0-9._+-]+$ ]] || die "$1 carries no single FUNEOS_VERSION tag"
    [[ -z ${FUNEOS_VERSION:-} || $v == "$FUNEOS_VERSION" ]] || die "$1 carries the FUNEOS_VERSION tag $v, not $FUNEOS_VERSION"
    echo "$v"
}

changes_cut() {
    local s
    s=$(cat "$1/seq")
    [[ $s != 0 ]] || s=$("$repo/build/sign/fwseq.sh" "${2%%-*}")
    python3 "$repo/build/sign/fwstate.py" imgchanges --changes "$repo/build/release/changes.txt" --seq "$s" \
        --out "$3" > /dev/null || die "no changes cut for $2 (seq $s) from build/release/changes.txt"
}

hooks_check() {
    local rc=0
    grep -qaF 'FUNEOS_WEB_HOOKS 1' "$1" || rc=$?
    ((rc != 0)) || die "$2 carries the web dev hooks (FUNEOS_WEB_HOOKS 1)"
    ((rc == 1)) || die "$2: read failed"
}

devctl_check() {
    local s rc l=('FUNEOS_DEVCTL 1' devctl.sock dev/devctl funeos-wadb)
    [[ $3 == 0 || $3 == 1 ]] || die "$2: devctl ${3:-unset}, want 0 or 1"
    [[ ${4:-1} == 0 || ${4:-1} == 1 ]] || die "$2: seams $4, want 0 or 1"
    [[ $3 == 0 && ${4:-1} == 0 ]] || l+=('funeos: walk start' /funeos.walk 'funeos: drag line refused' FUNEOS_AUTO \
        'funeos: auto step' FUNEOS_FILLCAPS 'funeos: mem fill')
    for s in "${l[@]}"; do
        rc=0
        grep -qaF "$s" "$1" || rc=$?
        ((rc <= 1)) || die "$2: read failed"
        [[ $3 == 1 || $rc == 1 ]] || die "$2 carries the dev control or a dev seam ($s)"
        [[ $3 == 0 || $rc == 0 || $s == FUNEOS_FILLCAPS || $s == 'funeos: mem fill' ]] ||
            die "$2 lacks the dev control or a dev seam ($s)"
    done
    [[ $3 == 0 && ${4:-1} == 1 ]] || return 0
    l=(FUNEOS_TEXT_RUNS FUNEOS_LOG_INFO FUNEOS_SYS_ROOT FUNEOS_SETUP_DISK FUNEOS_REQUIRE_MOUNT FUNEOS_NO_SCAN
        FUNEOS_NO_AUDIO FUNEOS_JACK FUNEOS_PLAY FUNEOS_SECS FUNEOS_STATS FUNEOS_BT FUNEOS_TOUCHLOG FUNEOS_TOUCHCAL
        FUNEOS_BACKLIGHT FUNEOS_LED FUNEOS_REMOTE_SW FUNEOS_WIFI_TOOL FUNEOS_WIFI_TXT FUNEOS_DISPLAY FD_PRESENT_SYNC
        FD_RAMPAGE FD_PAGE_FREE_US FUNEOS_GL_SIM FUNEOS_GL_DRAWTIME FUNEOS_GL_FRAMETIME FUNEOS_GL_OWNLOG dev/glenv
        /noflip /nopace /depth2 /upprobe /gpusim /nofontwork /sd_pause /nostart /ratedrop /nofullgen /noprepcut
        /noldac /nofastconn /btreport /rxa2dp /noahead /noease /norowreq /stepclock /movecheck /warptally /profall
        /proflabels /noleavewarm /nopostpone /nohead /saverorder /savercollide /nophonecard /phonebase /netoff
        /fetchwake /scrobprobe /scrobhour /linksock /layerfocus /panelgain /nouirt /rtspin /cfscanary /proffault
        /artmtime /artwalk /anongate /memfloor /glmiss /gllean /onbatt /lowbatt /batttemp /healthy_s
        /nomountscreen /nonextahead)
    for s in "${l[@]}"; do
        rc=0
        grep -qaF -- "$s" "$1" || rc=$?
        ((rc <= 1)) || die "$2: read failed"
        ((rc == 1)) || die "$2 reads a dev switch or dev flag ($s)"
    done
}

sidecar_reader() {
    case $1 in
        a30 | a40 | a50) sr_tool=build/a30/upg.py sr_part=android ;;
        dx160) sr_tool=build/dx160/upt.py sr_part=system ;;
        m500) sr_tool=build/m500/upt.py sr_part=rootfs ;;
        ap80) sr_tool=build/ap80/fw.sh sr_part=ubi ;;
        *) die "$2 is a Sidecar image of $1, a board with no reader for its system image" ;;
    esac
}

sidecar_system() {
    local e off size
    sr_info=$(python3 -I "$1/$sr_tool" info "$2") || die "$sr_tool info refuses $2"
    e=$(sed -n "s/^entry $sr_part offset \([0-9]*\) size \([0-9]*\) sha256 \([0-9a-f]*\)\$/\1 \2 \3/p" <<< "$sr_info")
    read -r off size sr_sha <<< "$e"
    [[ $off =~ ^[0-9]+$ && $size =~ ^[0-9]+$ && $sr_sha =~ ^[0-9a-f]{64}$ ]] || die "$sr_tool info names no $sr_part entry of $2"
    [[ ! -e $3 && ! -L $3 ]] || die "$3 exists: read it, then remove it"
    e=$(sed -n "s/^full $sr_part size \([0-9]*\) sha256 \([0-9a-f]*\)\$/\1 \2/p" <<< "$sr_info")
    if [[ -n $e ]]; then
        read -r size sr_sha <<< "$e"
        python3 -I "$1/$sr_tool" system "$2" "$3" || die "the $sr_part entry of $2 does not unpack"
        [[ $(stat -c %s "$3") == "$size" && $(sha256sum < "$3" | cut -c1-64) == "$sr_sha" ]] ||
            die "the $sr_part entry of $2 does not unpack to the $size bytes of sha256 $sr_sha its header names"
        return 0
    fi
    dd if="$2" of="$3" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none ||
        die "the $sr_part entry of $2 does not copy out"
    [[ $(stat -c %s "$3") == "$size" && $(sha256sum < "$3" | cut -c1-64) == "$sr_sha" ]] ||
        die "the $sr_part entry of $2 is not the $size bytes of sha256 $sr_sha its header names"
}

ext4_debugfs() {
    local v d
    v=$(sed -n 's/^ver=\([0-9.]*\)$/\1/p' "$1/build/pkg/e2fsprogs.sh")
    d=${FUNEOS_CACHE:-$HOME/.cache/funeos}/e2fsprogs-host-$v
    [[ -n $v && -x $d/debugfs ]] ||
        die "no e2fsprogs host build at $d: run build/pkg/e2fsprogs.sh host first, the e2fs_host step of image.sh"
    echo "$d/debugfs"
}

ext4_is() {
    local o
    o=$("$1" -R "stat $3" "$2" 2> "$2.err") || return 1
    [[ -z $(grep -v '^debugfs ' "$2.err") ]] && grep -q "^Inode: *[0-9]* *Type: $4 " <<< "$o"
}

sidecar_id() {
    local LC_ALL=C dbg k o v=() e=()
    sidecar_reader "$2" "$3"
    if [[ $sr_part == ubi ]]; then
        [[ ! -e $5 && ! -L $5 ]] || die "$5 exists: read it, then remove it"
        k=$(mktemp -d "$4/.ubi-id.XXXXXX") || die "cannot make a dir under $4"
        for o in FUNEOS_CACHE FUNEOS_PODMAN_ROOT FUNEOS_WORK; do
            [[ -z ${!o:-} ]] || e+=("$o=${!o}")
        done
        o=$(env -i PATH="$PATH" HOME="$HOME" "${e[@]}" "$1/$sr_tool" id "$3" "$k" 8>&- 9>&-) || die "$sr_tool id gives no SYSTEM.UBI of $3"
        [[ $(cut -d ' ' -f 1 <<< "$o") == $'board\nversion\nseq\nbuild' && -f $k/system && ! -L $k/system ]] ||
            die "$sr_tool id left no board, version, seq and build or no SYSTEM.UBI of $3"
        mv "$k/system" "$5" && rmdir "$k" || die "the SYSTEM.UBI of $3 does not move to $5"
        printf '%s\n' "$o" "system $(sha256sum < "$5" | cut -c1-64)"
        return 0
    fi
    if [[ $sr_part == rootfs ]]; then
        o=$(python3 -I "$1/$sr_tool" id "$3" "$4" "$5") || die "$sr_tool id gives no rootfs entry of $3"
        sed 's/^rootfs /system /' <<< "$o"
        return 0
    fi
    dbg=$(ext4_debugfs "$1") || exit 1
    sidecar_system "$1" "$3" "$5"
    for k in /etc /etc/funeos; do
        ext4_is "$dbg" "$5" "$k" directory || die "$k of $3 is no directory"
    done
    for k in board version seq build; do
        ext4_is "$dbg" "$5" "/etc/funeos/$k" regular || die "/etc/funeos/$k of $3 is no regular file"
        o=$("$dbg" -R "cat /etc/funeos/$k" "$5" 2> "$5.err") || die "debugfs refuses the $sr_part entry of $3"
        [[ -z $(grep -v '^debugfs ' "$5.err") && ${#o} -le 64 && $o =~ ^[[:graph:]]+$ ]] ||
            die "/etc/funeos/$k of $3 is not one printable value"
        v+=("$k $o")
    done
    rm -f "${5:?}.err"
    [[ ${v[2]} == "$(grep '^seq ' <<< "$sr_info")" ]] || die "$3 names $(grep '^seq ' <<< "$sr_info"), its etc/funeos/seq ${v[2]#* }"
    printf '%s\n' "${v[@]}" "system $sr_sha"
}

image_devctl_check() (
    kind=$1 img=$2 root=$3 fw=$4
    case $kind in
        Sidecar) sidecar_reader "$6" "$img" ;;
        V1Ota | A105Ab) ;;
        *) die "$img is a $kind image, a kind with no read of its system image for the dev control check" ;;
    esac
    d=$(mktemp -d "$5/.devctl-check.XXXXXX") || die "cannot make a dir under $5"
    trap 'mountpoint -q "$d/iso" && sudo -n umount "$d/iso"; mountpoint -q "$d/iso" || rm -rf "${d:?}"' EXIT
    if [[ $kind == V1Ota ]]; then
        mkdir "$d/iso" || die "cannot make $d/iso"
        sudo -n mount -t iso9660 -o loop,ro,nodev,nosuid,noexec "$img" "$d/iso" || die "$img does not mount"
        [[ -d $d/iso/ota_v0 && ! -L $d/iso/ota_v0 ]] || die "ota_v0 of $img is a symlink or no dir"
        l=$(find "$d/iso/ota_v0" -type l -print -quit) || die "find over ota_v0 of $img fails"
        [[ -z $l ]] || die "$img carries the symlink ${l#"$d/iso/"}"
        (cd "$root" && bash -c 'set -euo pipefail
            . "$0" imglist > /dev/null
            walk "$1/ota_v0" rootfs.squashfs "$2"' "$fw" "$d/iso" "$d/rootfs") >&2 ||
            die "the walk of $img to its rootfs.squashfs failed"
        sudo -n umount "$d/iso" || die "$img does not unmount"
    elif [[ $kind == A105Ab ]]; then
        python3 "$repo/build/sign/fwstate.py" upt-id --image "$img" --work "$d" --system "$d/rootfs" > /dev/null ||
            die "fwstate.py upt-id gives no system.img of $img"
    elif [[ $sr_part == ubi ]]; then
        "$fw" bins "$img" "$d" >&2 || die "$fw bins gives no usr/bin/funeos of $img"
        [[ -f $d/funeos && ! -L $d/funeos && -s $d/funeos && -f $d/names && ! -L $d/names ]] &&
            grep -qxF funeos "$d/names" || die "$fw bins left no usr/bin/funeos or names of $img"
        devctl_check "$d/funeos" "usr/bin/funeos of $img" 0
        rc=0
        grep -qxF funeos-devctl "$d/names" || rc=$?
        ((rc == 1)) || die "$img packs usr/bin/funeos-devctl, the dev control client, or its names do not read"
    elif [[ $sr_part == rootfs ]]; then
        python3 -I "$root/$sr_tool" id "$img" "$d" "$d/rootfs.tgz" > /dev/null || die "$sr_tool id gives no rootfs entry of $img"
        mkdir "$d/rn" || die "cannot make $d/rn"
        tar -xzf "$d/rootfs.tgz" -C "$d/rn" ./usr/bin/funeos || die "the rootfs entry of $img does not unpack usr/bin/funeos"
        [[ -f $d/rn/usr/bin/funeos && ! -L $d/rn/usr/bin/funeos ]] || die "usr/bin/funeos of $img is no regular file"
        devctl_check "$d/rn/usr/bin/funeos" "usr/bin/funeos of $img" 0
        l=$(tar -tzf "$d/rootfs.tgz") || die "the rootfs entry of $img does not list"
        ! grep -qxF ./usr/bin/funeos-devctl <<< "$l" || die "$img packs usr/bin/funeos-devctl, the dev control client"
    else
        dbg=$(ext4_debugfs "$root") || exit 1
        sidecar_system "$root" "$img" "$d/system.img"
        for p in /usr /usr/bin; do
            ext4_is "$dbg" "$d/system.img" "$p" directory || die "$p of $img is no directory"
        done
        ext4_is "$dbg" "$d/system.img" /usr/bin/funeos regular || die "usr/bin/funeos of $img is no regular file"
        "$dbg" -R "dump /usr/bin/funeos $d/funeos" "$d/system.img" > /dev/null 2> "$d/err" ||
            die "debugfs refuses the $sr_part entry of $img"
        [[ -z $(grep -v '^debugfs ' "$d/err") && -f $d/funeos ]] ||
            die "usr/bin/funeos of $img does not dump: $(grep -v '^debugfs ' "$d/err" | sed -n 1,3p)"
        devctl_check "$d/funeos" "usr/bin/funeos of $img" 0
        o=$("$dbg" -R "stat /usr/bin/funeos-devctl" "$d/system.img" 2> "$d/err") ||
            die "debugfs refuses the $sr_part entry of $img"
        [[ -z $(grep -v -e '^debugfs ' -e '^/usr/bin/funeos-devctl: File not found by ext2_lookup' "$d/err") ]] ||
            die "usr/bin/funeos-devctl of $img does not read: $(sed -n 1,3p "$d/err")"
        ! grep -q '^Inode:' <<< "$o" || die "$img packs usr/bin/funeos-devctl, the dev control client"
    fi
    [[ $kind == Sidecar ]] || rootfs_devctl_check "$d/rootfs" "$img" "$d"
)

rootfs_devctl_check() {
    local l
    unsquashfs -q -d "$3/rn" "$1" usr/bin/funeos > /dev/null || die "the rootfs of $2 does not unpack usr/bin/funeos"
    [[ -f $3/rn/usr/bin/funeos && ! -L $3/rn/usr/bin/funeos ]] || die "usr/bin/funeos of $2 is no regular file"
    devctl_check "$3/rn/usr/bin/funeos" "usr/bin/funeos of $2" 0
    l=$(unsquashfs -l "$1") || die "the rootfs of $2 does not list"
    ! grep -qxF squashfs-root/usr/bin/funeos-devctl <<< "$l" || die "$2 packs usr/bin/funeos-devctl, the dev control client"
}

size_check() {
    local rc=0
    grep -qaF 'FUNEOS_FATCK_SIZE 1' "$1" || rc=$?
    ((rc != 0)) || die "$1 carries the fatck test size seam (FUNEOS_FATCK_SIZE 1)"
    ((rc == 1)) || die "$1: read failed"
}

web_list() {
    local l f
    l=$(cd "$1" && find . -mindepth 1 ! -type d -printf '%P\n' | LC_ALL=C sort) || die "$1 does not list"
    mapfile -t webfiles <<< "$l"
    for f in "${webfiles[@]}"; do
        [[ -f $1/$f && ! -L $1/$f ]] || die "$1/$f is not a regular file"
    done
}

web_budget() {
    local o=$1 f n=0 h
    web_list "$o/web"
    for f in "${webfiles[@]}"; do
        [[ $f == manifest ]] || n=$((n + $(stat -c %s "$o/web/$f")))
    done
    ((n <= 262144)) || die "$o/web holds $n gz bytes, over the 262144 byte (256 KiB) web budget"
    h=$(stat -c %s "$o/$arch/funeos-web")
    ((h <= 524288)) || die "$o/$arch/funeos-web is $h bytes stripped, over the 524288 byte (512 KiB) helper budget"
    echo "fw-$b: web $n of 262144 gz bytes, helper $h of 524288 bytes"
}

face_set() {
    fonts=("$1/selawkl.ttf" "$1/selawk.ttf" "$1/selawkb.ttf" "$1/selawksl.ttf" "$1/selawksb.ttf" "$1/OFL.txt"
        "$1"/NotoSans-*.ttf "$1/NotoSans-OFL.txt"
        "$1"/NotoSansArabic-*.ttf "$1"/NotoSansHebrew-*.ttf "$1"/NotoSansThai-*.ttf "$1/NotoSansArabic-OFL.txt"
        "$1/NotoSansHebrew-OFL.txt" "$1/NotoSansThai-OFL.txt"
        "$1"/NotoSansDevanagari-*.ttf "$1/NotoSansDevanagari-OFL.txt" "$1"/NotoSansLao-*.ttf "$1/NotoSansLao-OFL.txt"
        "$1"/NotoSerifJP-*.otf "$1/NotoSerifJP-OFL.txt")
}

face_files() {
    local prim letter ranged serif ui style= f lic=()
    prim=$(sed -n 's/^const char\* kFaceFiles\[Fonts::kPrimFaces\] = {\(.*\)};$/\1/p' "$repo/player/gfx/font.cpp" | tr -d '",')
    [[ -n $prim ]] || die "no kFaceFiles list in player/gfx/font.cpp"
    letter=$(sed -n 's/^const char\* kLetterFace = "\([^"]*\)";$/\1/p' "$repo/player/gfx/font.cpp")
    [[ -n $letter ]] || die "no kLetterFace in player/gfx/font.cpp"
    ranged=$(sed -n '/^std::vector<RangedFace> ranged_faces(/,/^}/s|.*dir + "/\([^"]*\)".*|\1|p' "$repo/player/gfx/shape.cpp" | paste -sd' ')
    [[ -n $ranged ]] || die "no ranged_faces list in player/gfx/shape.cpp"
    serif=$(sed -n 's/^const char\* kSerifFace = "\([^"]*\)";$/\1/p' "$repo/player/gfx/font.cpp")
    [[ -n $serif ]] || die "no kSerifFace in player/gfx/font.cpp"
    [[ ${1:-} != ramdisk ]] || serif=
    if [[ ${1:-} != ramdisk ]]; then
        ui=$("$repo/build/lib/trait.sh" "$b" kStyleUi) || die "no kStyleUi in the $b board facts"
        if [[ $ui == 1 ]]; then
            style=$(sed -n '/^const char\* kStyleFiles\[Fonts::kStyleFaces\] = {/,/};$/p' "$repo/player/gfx/font.cpp" |
                paste -sd' ' | sed -n 's/^const char\* kStyleFiles\[Fonts::kStyleFaces\] = {\(.*\)};$/\1/p' |
                tr -d '",' | tr -s ' ')
            [[ -n $style ]] || die "no kStyleFiles list in player/gfx/font.cpp"
            lic+=("${style%%-*}-OFL.txt")
        fi
    fi
    for f in $letter $ranged $serif; do
        [[ " ${lic[*]} " == *" ${f%-*}-OFL.txt "* ]] || lic+=("${f%-*}-OFL.txt")
    done
    echo "$prim $letter $ranged${serif:+ $serif}${style:+ $style} ${lic[*]}"
}

player_faces() {
    local run=() faces f
    [[ ${3:-} == sudo ]] && run=(sudo -n)
    faces=$(face_files) || exit 1
    for f in $faces; do
        "${run[@]}" test -s "$1/usr/share/funeos/fonts/$f" ||
            die "usr/share/funeos/fonts/$f, a font file Fonts::open needs, is not in $2"
    done
    echo "fw-$b: usr/share/funeos/fonts in $2 holds the player's faces $faces"
}

font_check() {
    local root=$1 run=() p face lic hit
    [[ ${3:-} == sudo ]] && run=(sudo -n)
    while IFS= read -r p; do
        hit=
        while read -r face lic; do
            [[ $p == $face ]] || continue
            "${run[@]}" test -s "$root/$lic" || die "$p is in $2 with no $lic"
            hit=1
            break
        done < "$repo/build/lib/fontlic.txt"
        [[ -n $hit ]] || die "$p is in $2 with no row in build/lib/fontlic.txt"
    done < <("${run[@]}" find "$root" -type f \( -iname '*.ttf' -o -iname '*.otf' -o -iname '*.ttc' \) -printf '%P\n' | LC_ALL=C sort)
    echo "fw-$b: every face in $2 has its license text"
}

stock_font_texts() {
    local fl face lic p
    fl=$("$repo/build/pkg/fontlic.sh" | tail -n 1) || die "build/pkg/fontlic.sh failed"
    while read -r face lic; do
        for p in $(cd "$1" && compgen -G "$face" || true); do
            awk -v p="$p" '$0 == p || index(p, $0 "/") == 1 {f = 1} END {exit !f}' "$2" && continue
            [[ -f $fl/licenses/${lic##*/} ]] || die "stock $p ships with no ${lic##*/} from build/pkg/fontlic.sh"
            install -D -m 664 "$fl/licenses/${lic##*/}" "$3/$lic"
        done
    done < "$repo/build/lib/fontlic.txt"
}

own_terms() {
    local f own
    for f in "$@"; do
        own=$repo/build/lib/licenses/${f##*/}
        [[ -f $own ]] || continue
        { printf '\n%s\n\n' "$(printf '=%.0s' {1..76})"; cat "$own"; } >> "$f"
    done
}

alsa_tree() {
    local rows k p
    rows=$(python3 "$repo/build/lib/alsalist.py" "$1/usr/share/alsa" "$2/alsa") || die "build/lib/alsalist.py failed"
    [[ $(grep -v '^delete ' <<< "$rows") == "$(cat "$repo/$3")" ]] ||
        die "$3 is not what build/lib/alsalist.py lists for the stock and the bt out usr/share/alsa"
    [[ $(sed -n 's/^delete //p' <<< "$rows") == "$(grep '^usr/share/alsa/' "$repo/$4")" ]] ||
        die "$4 does not delete the usr/share/alsa paths build/lib/alsalist.py lists"
    while read -r k p; do
        install -D -m 664 "$2/alsa/${p#usr/share/alsa/}" "$5/$p"
    done < "$repo/$3"
}
