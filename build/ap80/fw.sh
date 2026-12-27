#!/usr/bin/env bash
set -euo pipefail

b=ap80
arch=mips
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || { echo "fw: SOURCE_DATE_EPOCH $epoch, want seconds" >&2; exit 2; }
image=funeos-fw:$(cat "$repo/build/lib/container/Containerfile" "$repo/build/lib/container/ubi-requirements.txt" "$repo/build/lib/container/sortdir.c" | sha256sum | cut -c1-12)
pm=(podman)
if [[ -n ${FUNEOS_PODMAN_ROOT:-} ]]; then
    pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
fi
ovl=$work/overlay
bbstock=$work/tempotec-v1/rootfs/bin/busybox
sources=(player:build/ap80/adb player:build/rootfs player:build/ap80/rootfs)
lists=(build/ap80/player.delete)
unused=(usr/libexec/funeos-startkeep)
tools=(funeos funeos-fbmsg funeos-rescue funeos-fatck funeos-syncfs funeos-flock funeos-fwsig funeos-wdt)
fs=ubifs

die() {
    echo "fw: $*" >&2
    exit 1
}

. "$repo/build/lib/identity.sh"
. "$repo/build/lib/lfmkeys.sh"
. "$repo/build/sign/kinds.sh"

variants() {
    echo stock
    printf '%s\n' "${sources[@]%%:*}" | LC_ALL=C sort -u
}

adbd_file() {
    "$repo/build/pkg/adbd/build.sh" "$arch" || die "build/pkg/adbd/build.sh $arch failed"
    [[ -z ${1:-} ]] || install -D -m 775 "${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}/$arch/adbd" "$1/usr/bin/adbd"
}

stage() {
    local s v f names
    names=$(printf '%s\n' "${sources[@]%%:*}")
    for v in "$@"; do
        grep -qxF "$v" <<< "$names" || { echo "fw: no variant $v, variants: $(variants | tr '\n' ' ')" >&2; exit 1; }
        rm -rf "${ovl:?}/$v"
        mkdir -p "$ovl/$v"
        for s in "${sources[@]}"; do
            [[ ${s%%:*} == "$v" ]] || continue
            while IFS= read -r f; do
                [[ ! -e $ovl/$v/$f && ! -L $ovl/$v/$f ]] || { echo "fw: $v/$f is in more than one source of ${sources[*]}" >&2; exit 1; }
            done < <(cd "$repo/${s#*:}" && find . ! -type d)
            cp -a "$repo/${s#*:}/." "$ovl/$v/"
        done
        for f in "${unused[@]}"; do
            rm "${ovl:?}/$v/$f"
        done
    done
    for f in "${lists[@]}"; do
        cp "$repo/$f" "$ovl/"
    done
}

usage() {
    cat >&2 <<EOF
usage: fw.sh image
       fw.sh unpack STOCK.upt
       fw.sh pack VARIANT
       fw.sh verify VARIANT
       fw.sh all
       fw.sh seq FILE
       fw.sh bins FILE DIR
       fw.sh id FILE DIR
       fw.sh tree UBI DIR
       fw.sh parts FILE
       fw.sh inputs
       fw.sh imglist
Work tree: \$FUNEOS_WORK (default work/ in the repo). Variants: $(variants | tr '\n' ' ')
seq FILE prints the seq in etc/funeos/seq of an ap80.upt's SYSTEM.UBI, 0 included, which build/sign/fw-sign.sh
holds to the tag's; a file without it fails.
bins FILE DIR writes usr/bin/funeos of an ap80.upt's SYSTEM.UBI to DIR/funeos and the names in its usr/bin to DIR/names,
which build/lib/identity.sh reads for the dev control.
id FILE DIR writes the SYSTEM.UBI of an ap80.upt to DIR/system and prints its board, version, seq and build, and tree UBI
DIR writes the root of a SYSTEM.UBI into the empty DIR; build/lib/identity.sh and build/sign/pl-sign.sh read them.
parts FILE holds the kernel of an ap80.upt to the md5 in its UPDATE.TXT and to the kernel/ tree its FUNEOS.ID names, dev for
a kernel of \$FUNEOS_AP80_KERNEL, and VERSION.TXT and _GITIGNO. to the stock file of image.conf. It has no UBOOT.BIN.
Kernel: kernel/build.sh ap80's output, \$FUNEOS_KERNEL_OUT/ap80 (default ../<repo>-kernel-out/ap80), in the player variant.
\$FUNEOS_AP80_KERNEL names another output dir, for dev images only.
inputs builds and checks what the player stage reads, for build/release/release-build.sh --player. imglist prints the path
of the image, relative to \$FUNEOS_WORK; build/sign/pl-sign.sh sources this file with it and runs stage_inputs and
stage_rootfs.
EOF
    exit 2
}

fsck_files() {
    local dst=$1 exf=$2 x
    x=$("$repo/build/lib/trait.sh" ap80 kFsckExfat) || die "no kFsckExfat in the ap80 board facts"
    [[ $x == /usr/lib/funeos/fsck/fsck.exfat ]] || die "kFsckExfat '$x' in the ap80 board facts, fw-in.sh packs /usr/lib/funeos/fsck/fsck.exfat"
    install -D -m 775 "$exf/fsck.exfat" "$dst$x"
}

web_files() {
    local dst=$1 o=$2 wr f webfiles
    wr=$("$repo/build/lib/trait.sh" ap80 kWebRoot) || die "no kWebRoot in the ap80 board facts"
    [[ $wr == /usr/share/funeos ]] || die "kWebRoot $wr in the ap80 board facts, the web pages go beside the player's fonts in /usr/share/funeos"
    install -D -m 755 "$o/$arch/funeos-web" "$dst/usr/libexec/funeos-web/funeos-web"
    web_list "$o/web"
    for f in "${webfiles[@]}"; do
        install -D -m 664 "$o/web/$f" "$dst$wr/web/$f"
    done
}

accounts() {
    local dst=$1 a n id f ids=" "
    mkdir -p "$dst/etc"
    for f in passwd group; do
        cat "$work/stock/rootfs/etc/$f" > "$dst/etc/$f"
    done
    for a in kMtpId kWebId kDhcpId kFsckId; do
        n=${a#k} n=${n%Id} n=${n,,}
        id=$("$repo/build/lib/trait.sh" ap80 "$a") || die "no $a in the ap80 board facts"
        ((id > 0)) || die "$a $id in the ap80 board facts, the $n account needs an id above 0"
        [[ $ids != *" $id "* ]] || die "$a $id is the id of another account"
        ids+="$id "
        for f in passwd group; do
            awk -F: -v n="$n" -v id="$id" '$1 == n || $3 == id {f = 1} END {exit f}' "$work/stock/rootfs/etc/$f" ||
                die "id $id or the name $n is taken in the stock /etc/$f"
        done
        echo "$n:x:$id:$id:$n:/:/bin/false" >> "$dst/etc/passwd"
        echo "$n:x:$id:" >> "$dst/etc/group"
    done
    awk -F: -v OFS=: '$1 == "root" || $1 == "default" {$2 = "*"} 1' "$work/stock/rootfs/etc/shadow" > "$dst/etc/shadow"
    chmod 664 "$dst/etc/passwd" "$dst/etc/group" "$dst/etc/shadow"
}

tool_list() {
    case $("$repo/build/lib/trait.sh" ap80 kPlayerPkg) in
        0) ;;
        1) [[ " ${tools[*]} " == *" funeos-plslot "* ]] || tools+=(funeos-plslot) ;;
        *) die "no kPlayerPkg in the ap80 board facts" ;;
    esac
}

player_inputs() {
    face_set "$o/fonts"
    tool_list
    [[ $("$repo/build/lib/trait.sh" ap80 kPlayerKeepData) == 0 ]] ||
        die "kPlayerKeepData of the ap80 board facts is not 0, the image has no etc/funeos/keepdata"
    for f in "${tools[@]/#/$o/$arch/}" "$o/$arch/funeos-web" "$o/web/manifest" "$o/seq" "$o/devctl" "$o/datatable" "$o/formats" \
        "${fonts[@]}"; do
        [[ -f $f ]] || die "no $f, run player/build.sh mips"
    done
    [[ -f $mtp/$arch/umtprd ]] || die "no $mtp/$arch/umtprd, run BOARD=ap80 player/mtp/build.sh $arch"
    web_budget "$o"
    grep -q "^ours=.*$(md5sum < "$repo/build/ap80/rootfs/etc/funeos/logo.raw" | cut -c1-32)" \
        "$repo/build/ap80/rootfs/etc/init.d/S36_funeos_logo" || die "S36_funeos_logo's ours lacks the md5 of etc/funeos/logo.raw"
    release_keys "$o"
    hooks_check "$o/$arch/funeos" "$o/$arch/funeos"
    devctl_check "$o/$arch/funeos" "$o/$arch/funeos" "$(cat "$o/devctl")"
    for f in "${tools[@]}"; do
        size_check "$o/$arch/$f"
    done
    exf=$("$repo/build/pkg/exfatprogs.sh" | tail -n 1) || die "build/pkg/exfatprogs.sh failed"
    mtd=$("$repo/build/pkg/mtd-utils.sh" | tail -n 1) || die "build/pkg/mtd-utils.sh failed"
    bb=$(BOARD=v1 FUNEOS_BUSYBOX_STOCK=$bbstock "$repo/build/pkg/busybox.sh" "$arch") ||
        die "build/pkg/busybox.sh $arch failed"
    bb=${bb%/bin}
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad && -f $bt/bin/amixer && -f $bt/alsa/alsa.conf &&
        -f $bt/bin/dbus-daemon && -f $bt/bin/hciattach && -f $bt/bin/funeos-psload && -f $bt/bin/btmgmt ]] ||
        { echo "fw: no Bluetooth build in $bt/bin, run player/bt/build.sh" >&2; exit 1; }
    FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
}

stock_line() {
    local l
    l=$(awk '$1 == "unpack" {$1 = ""; print substr($0, 2)}' "$repo/build/ap80/image.conf")
    [[ $l =~ ^([a-z0-9][a-z0-9._/-]*)\ ([0-9a-f]{64})$ ]] || die "build/ap80/image.conf has no one unpack line of PATH SHA256"
    stock_path=${BASH_REMATCH[1]} stock_sha=${BASH_REMATCH[2]}
}

stock_check() {
    [[ -f $1 && $(sha256sum < "$1" | cut -c1-64) == "$stock_sha" ]] ||
        die "$1 is not the stock file $stock_sha of build/ap80/image.conf"
}

stage_inputs() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out} bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} fonts f exf mtd bb
    local mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out} stock_path stock_sha
    stock_line
    stock_check "$work/$stock_path"
    player_inputs
    adbd_file
    for f in noto-cjk nanum; do
        [[ -s ${FUNEOS_PKG_OUT:-$repo/build/pkg/out}/fontlic/licenses/$f.txt ]] ||
            die "no $f.txt from build/pkg/fontlic.sh, run build/ap80/fw.sh inputs"
    done
}

run_image() {
    iid=$("${pm[@]}" image inspect --format '{{.Id}}' "$image" 2> /dev/null) && [[ $iid =~ ^[0-9a-f]{64}$ ]] ||
        die "no podman image $image, run build/ap80/fw.sh image"
}

stage_rootfs() {
    local stock_path stock_sha
    run_image
    stock_line
    [[ -d $dir && ! -e $dir/stock.upt && ! -e $dir/stock && ! -e $dir/overlay && ! -e $dir/stage && ! -L $dir/stage ]] ||
        die "$dir is no dir or holds a stage"
    cp --no-preserve=all "$work/$stock_path" "$dir/stock.upt"
    stock_check "$dir/stock.upt"
    local work=$dir ovl=$dir/overlay
    run stock /work/stock.upt /work/stock
    stage $(variants | grep -vx stock)
    player_files
    run stage /work/stock player
    find "$dir/stock/stage-player" -type d ! -perm -700 -exec chmod u+rwx {} \; ||
        die "the dirs of the player stage do not open"
    mv "$dir/stock/stage-player" "$dir/stage"
    echo "fw: $dir/stage is the player variant's root, by $image $iid"
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out} bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} dst=$ovl/player
    local mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out} fonts f ver exf mtd bb
    player_inputs
    adbd_file "$dst"
    install -D -m 775 -t "$dst/usr/bin" "${tools[@]/#/$o/$arch/}"
    install -D -m 775 -t "$dst/etc/init.d" "$repo/build/x1600/rootfs/etc/init.d/S12z_funeos_rescue"
    install -D -m 775 "$repo/kernel/rootfs/etc/init.d/S10z_funeos_pstore" "$dst/etc/init.d/S31_funeos_pstore"
    install -D -m 664 -t "$dst/usr/share/funeos/fonts" "${fonts[@]}"
    install -D -m 664 -t "$dst/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    mkdir -p "$dst/etc/funeos"
    "$repo/build/lib/vfatopts.sh" ap80 > "$dst/etc/funeos/vfat.opts"
    chmod 664 "$dst/etc/funeos/vfat.opts"
    "$repo/build/lib/vfatopts.sh" ap80 group > "$dst/etc/funeos/card.opts"
    chmod 664 "$dst/etc/funeos/card.opts"
    install -D -m 775 "$exf/mkfs.exfat" "$dst/usr/sbin/mkfs.exfat"
    install -D -m 775 -t "$dst/usr/sbin" "$mtd/flash_erase" "$mtd/ubimkvol"
    install -D -m 755 "$bb/bin/busybox" "$dst/bin/busybox"
    ln -s ../bin/busybox "$dst/sbin/mkdosfs"
    fsck_files "$dst" "$exf"
    web_files "$dst" "$o"
    install -D -m 775 -t "$dst/usr/bin" "$mtp/$arch/umtprd"
    accounts "$dst"
    install -m 664 "$o/seq" "$dst/etc/funeos/seq"
    install -m 664 "$o/datatable" "$dst/etc/funeos/datatable"
    install -m 664 "$o/formats" "$dst/etc/funeos/formats"
    trust_class "$o" > "$dst/etc/funeos/trust"
    chmod 664 "$dst/etc/funeos/trust"
    testkey_mark "$o" > "$dst/etc/funeos/testkey"
    chmod 664 "$dst/etc/funeos/testkey"
    md5sum < "$o/$arch/funeos" | cut -c1-32 > "$dst/etc/funeos/build"
    chmod 664 "$dst/etc/funeos/build"
    ver=$(version_of "$o/$arch/funeos") || exit 1
    echo "$ver" > "$dst/etc/funeos/version"
    chmod 664 "$dst/etc/funeos/version"
    changes_cut "$o" "$ver" "$dst/etc/funeos/changes"
    chmod 664 "$dst/etc/funeos/changes"
    player_faces "$dst" "the player overlay"
    install -D -m 775 -t "$dst/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad" "$bt/bin/hciattach" \
        "$bt/bin/funeos-psload"
    install -D -m 775 -t "$dst/usr/bin" "$bt/bin/amixer" "$bt/bin/dbus-daemon" "$bt/bin/btmgmt"
    alsa_tree "$work/stock/rootfs" "$bt" build/ap80/alsa.txt build/ap80/player.delete "$dst"
    local lic=("$o/licenses" "$o/audio/licenses" "$bt/licenses" "$bt/licenses-ap80" "$exf/licenses" "$mtp/licenses"
        "$mtd/licenses" "${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}/licenses") d
    rm -rf "$dst/usr/share/doc/funeos/licenses"
    for d in "${lic[@]}"; do
        compgen -G "$d/*.txt" > /dev/null || { echo "fw: no license texts in $d" >&2; exit 1; }
        install -D -m 664 -t "$dst/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
    install -m 664 "$bb/LICENSE" "$dst/usr/share/doc/funeos/licenses/busybox.txt"
    install -m 664 "$repo/kernel/COPYING" "$dst/usr/share/doc/funeos/licenses/linux.txt"
    stock_font_texts "$work/stock/rootfs" "$repo/build/ap80/player.delete" "$dst"
}

release_name() {
    local v
    kind_file "$repo" ap80 || die "build/lib/trait.sh reads no release file of ap80"
    [[ $kf_name =~ ^[A-Za-z0-9_][A-Za-z0-9._-]*\.upt$ ]] ||
        die "the ap80 release file '$kf_name' of build/sign/kinds.sh is not a NAME.upt file name"
    for v in $(variants); do
        [[ $kf_name != "funeos-$v.upt" ]] || die "the ap80 release file $kf_name is the $v variant's own file"
    done
    echo "$kf_name"
}

kernel_dir() {
    local k=${FUNEOS_AP80_KERNEL:-${FUNEOS_KERNEL_OUT:-$repo-kernel-out}/ap80} want have line
    [[ -f $k/xImage && -f $k/report.txt ]] || die "no xImage and report.txt in $k, run kernel/build.sh ap80"
    k=$(realpath "$k")
    [[ $(md5sum < "$k/xImage" | cut -c1-32) == "$(sed -n 's/^xImage [0-9]* \([0-9a-f]*\)$/\1/p' "$k/report.txt")" ]] ||
        die "$k/xImage is not the one in its report.txt"
    if [[ -z ${FUNEOS_AP80_KERNEL:-} ]]; then
        want=$("$repo/kernel/build.sh" hash ap80) || die "kernel/build.sh hash ap80 failed"
        have=$(awk '$1 == "tree" {print $2}' "$k/report.txt")
        [[ $have == "$want" ]] || die "$k is built from tree ${have:-none}, kernel/ is $want, run kernel/build.sh ap80"
        line=$(sed -n 's/^cmdline //p' "$k/report.txt")
        [[ -n $line && $line != *' es9218.'* && $line != *' ap80_axp.'* ]] ||
            die "the command line of $k holds a value for the first runs on a player: ${line:-none}"
    fi
    echo "$k"
}

kernel_args() {
    local k
    k=$(kernel_dir) || exit 1
    kmount=(-v "$k:/ap80-kernel:ro" -e FUNEOS_AP80_KERNEL=/ap80-kernel -e FUNEOS_AP80_KTREE="$([[ -z ${FUNEOS_AP80_KERNEL:-} ]] &&
        "$repo/kernel/build.sh" hash ap80 || echo dev)")
}

kmount=()
run() {
    local c=()
    [[ -n ${iid:-} ]] || run_image
    [[ $1 != verify || $3 != player ]] || c=(-v "$cache:/cache:ro" -e FUNEOS_CACHE=/cache
        -v "$(realpath "${FUNEOS_PLAYER_OUT:-$repo/player/out}"):/player-out:ro" -e FUNEOS_PLAYER_OUT=/player-out)
    "${pm[@]}" run --rm --pull=never --network none -e SOURCE_DATE_EPOCH="$epoch" -v "$repo:/src:ro" -v "$work:/work" "${kmount[@]}" "${c[@]}" \
        "$iid" bash /src/build/ap80/fw-in.sh "$@"
}

have_image() {
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
    run_image
}

mkdir -p "$work/out"
case ${1:-} in
    image)
        "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
        echo "fw: image $image"
        ;;
    unpack)
        [[ -f ${2:-} ]] || usage
        [[ $(realpath "$2") == "$(realpath -m "$work/stock.upt")" ]] || cp "$2" "$work/stock.upt"
        have_image
        run unpack /work/stock.upt /work/stock
        ;;
    pack)
        [[ -n ${2:-} ]] || usage
        [[ $2 == stock ]] || stage "$2"
        if [[ $2 == player ]]; then
            kernel_args
            player_files
            name=$(release_name) || exit 1
            rm -f "$work/out/$name" "$work/out/$name.sig"
        fi
        run pack /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    verify)
        [[ -n ${2:-} ]] || usage
        [[ $2 != player ]] || kernel_args
        run verify /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    all)
        python3 "$repo/build/ap80/fbioctl.py" "$repo/kernel/patches/ap80-fb.patch" "$repo/player/board/ap80.h" || exit 1
        have_image
        kernel_args
        stage $(variants | grep -vx stock)
        player_files
        name=$(release_name) || exit 1
        rm -f "$work/out/$name" "$work/out/$name.sig"
        for v in $(variants); do
            run pack /work/stock "$v" "/work/out/funeos-$v.upt"
            LFM_SUDO=1 lfm_scan_stage "$work/stock/stage-$v" "${FUNEOS_PLAYER_OUT:-$repo/player/out}/gen/scrobkey_data.cpp" ||
                die "the Last.fm scan of the $v stage failed"
            run verify /work/stock "$v" "/work/out/funeos-$v.upt"
        done
        cp "$work/out/funeos-player.upt" "$work/out/$name"
        echo "fw: $work/out/$name is funeos-player.upt"
        ;;
    seq)
        [[ $# == 2 && -f $2 ]] || usage
        have_image
        "${pm[@]}" run --rm --pull=never --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/seq.upt:ro" "$iid" \
            bash /src/build/ap80/fw-in.sh seq /seq.upt "$2"
        ;;
    bins)
        [[ $# == 3 && -f $2 && -d $3 ]] || usage
        have_image
        "${pm[@]}" run --rm --pull=never --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/bins.upt:ro" \
            -v "$(realpath "$3"):/bins" "$iid" bash /src/build/ap80/fw-in.sh bins /bins.upt "$2" /bins
        ;;
    id)
        [[ $# == 3 && -f $2 && -d $3 ]] || usage
        have_image
        "${pm[@]}" run --rm --pull=never --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/id.upt:ro" \
            -v "$(realpath "$3"):/id" "$iid" bash /src/build/ap80/fw-in.sh id /id.upt "$2" /id
        ;;
    tree)
        [[ $# == 3 && -f $2 && -d $3 ]] || usage
        run_image
        "${pm[@]}" run --rm --pull=never --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/system.ubi:ro" \
            -v "$(realpath "$3"):/tree" "$iid" bash /src/build/ap80/fw-in.sh tree /system.ubi "$2" /tree
        ;;
    parts)
        [[ $# == 2 && -f $2 ]] || usage
        run_image
        stock_line
        stock_check "$work/$stock_path"
        "${pm[@]}" run --rm --pull=never --network none -v "$repo:/src:ro" -v "$(realpath "$work/$stock_path"):/stock.upt:ro" \
            -v "$(realpath "$2"):/parts.upt:ro" "$iid" bash /src/build/ap80/fw-in.sh parts /stock.upt /parts.upt "$2" \
            "$("$repo/kernel/build.sh" hash ap80)"
        ;;
    inputs)
        [[ $# == 1 ]] || usage
        "$repo/build/pkg/fontlic.sh" > /dev/null || die "build/pkg/fontlic.sh failed"
        stage_inputs
        have_image
        echo "fw: the stage inputs hold"
        ;;
    imglist)
        [[ $# == 1 ]] || usage
        tool_list
        name=$(release_name) || exit 1
        echo "out/$name"
        ;;
    *)
        usage
        ;;
esac
