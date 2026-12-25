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
sources=(adb:build/ap80/adb player:build/rootfs player:build/ap80/rootfs)
lists=(build/ap80/player.base build/ap80/player.delete)
tools=(funeos funeos-fbmsg funeos-rescue funeos-fatck funeos-syncfs funeos-flock funeos-fwsig funeos-wdt)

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
Work tree: \$FUNEOS_WORK (default work/ in the repo). Variants: $(variants | tr '\n' ' ')
seq FILE prints the seq in etc/funeos/seq of an ap80.upt's SYSTEM.UBI, 0 included, which build/sign/fw-sign.sh
holds to the tag's; a file without it fails.
bins FILE DIR writes usr/bin/funeos of an ap80.upt's SYSTEM.UBI to DIR/funeos and the names in its usr/bin to DIR/names,
which build/lib/identity.sh reads for the dev control.
EOF
    exit 2
}

fsck_files() {
    local dst=$1 exf=$2 x id f
    x=$("$repo/build/lib/trait.sh" ap80 kFsckExfat) || die "no kFsckExfat in the ap80 board facts"
    id=$("$repo/build/lib/trait.sh" ap80 kFsckId) || die "no kFsckId in the ap80 board facts"
    [[ $x == /usr/lib/funeos/fsck/fsck.exfat ]] || die "kFsckExfat '$x' in the ap80 board facts, fw-in.sh packs /usr/lib/funeos/fsck/fsck.exfat"
    ((id > 0)) || die "kFsckId $id in the ap80 board facts, ${x#/} runs as an account with an id above 0"
    for f in passwd group; do
        awk -F: -v id="$id" '$1 == "fsck" || $3 == id {f = 1} END {exit f}' "$work/stock/rootfs/etc/$f" ||
            die "id $id or the name fsck is taken in the stock /etc/$f"
    done
    install -D -m 775 "$exf/fsck.exfat" "$dst$x"
    { cat "$work/stock/rootfs/etc/passwd"; echo "fsck:x:$id:$id:fsck:/:/bin/false"; } > "$dst/etc/passwd"
    { cat "$work/stock/rootfs/etc/group"; echo "fsck:x:$id:"; } > "$dst/etc/group"
    chmod 664 "$dst/etc/passwd" "$dst/etc/group"
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out} dst=$ovl/player fonts f ver exf
    face_set "$o/fonts"
    case $("$repo/build/lib/trait.sh" ap80 kPlayerPkg) in
        0) ;;
        1) tools+=(funeos-plslot) ;;
        *) die "no kPlayerPkg in the ap80 board facts" ;;
    esac
    [[ $("$repo/build/lib/trait.sh" ap80 kPlayerKeepData) == 0 ]] ||
        die "kPlayerKeepData of the ap80 board facts is not 0, the image has no etc/funeos/keepdata"
    for f in "${tools[@]/#/$o/$arch/}" "$o/seq" "$o/devctl" "$o/datatable" "$o/formats" "${fonts[@]}"; do
        [[ -f $f ]] || die "no $f, run player/build.sh mips"
    done
    grep -q "^ours=.*$(md5sum < "$repo/build/ap80/rootfs/etc/funeos/logo.raw" | cut -c1-32)" \
        "$repo/build/ap80/rootfs/etc/init.d/S36_funeos_logo" || die "S36_funeos_logo's ours lacks the md5 of etc/funeos/logo.raw"
    release_keys "$o"
    hooks_check "$o/$arch/funeos" "$o/$arch/funeos"
    devctl_check "$o/$arch/funeos" "$o/$arch/funeos" "$(cat "$o/devctl")"
    for f in "${tools[@]}"; do
        size_check "$o/$arch/$f"
    done
    install -D -m 775 -t "$dst/usr/bin" "${tools[@]/#/$o/$arch/}"
    install -D -m 775 -t "$dst/etc/init.d" "$repo/build/x1600/rootfs/etc/init.d/S12z_funeos_rescue"
    install -D -m 664 -t "$dst/usr/share/funeos/fonts" "${fonts[@]}"
    install -D -m 664 -t "$dst/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    mkdir -p "$dst/etc/funeos"
    "$repo/build/lib/vfatopts.sh" ap80 > "$dst/etc/funeos/vfat.opts"
    chmod 664 "$dst/etc/funeos/vfat.opts"
    "$repo/build/lib/vfatopts.sh" ap80 group > "$dst/etc/funeos/card.opts"
    chmod 664 "$dst/etc/funeos/card.opts"
    exf=$("$repo/build/pkg/exfatprogs.sh" | tail -n 1) || die "build/pkg/exfatprogs.sh failed"
    install -D -m 775 "$exf/mkfs.exfat" "$dst/usr/sbin/mkfs.exfat"
    fsck_files "$dst" "$exf"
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
    local bt=${FUNEOS_BT_OUT:-$repo/player/bt/out}
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad && -f $bt/bin/amixer && -f $bt/alsa/alsa.conf &&
        -f $bt/bin/dbus-daemon && -f $bt/bin/hciattach && -f $bt/bin/funeos-psload && -f $bt/bin/btmgmt ]] ||
        { echo "fw: no Bluetooth build in $bt/bin, run player/bt/build.sh" >&2; exit 1; }
    FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    install -D -m 775 -t "$dst/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad" "$bt/bin/hciattach" \
        "$bt/bin/funeos-psload"
    install -D -m 775 -t "$dst/usr/bin" "$bt/bin/amixer" "$bt/bin/dbus-daemon" "$bt/bin/btmgmt"
    alsa_tree "$work/stock/rootfs" "$bt" build/ap80/alsa.txt build/ap80/player.delete "$dst"
    local lic=("$o/licenses" "$o/audio/licenses" "$bt/licenses" "$bt/licenses-ap80" "$exf/licenses") d
    rm -rf "$dst/usr/share/doc/funeos/licenses"
    for d in "${lic[@]}"; do
        compgen -G "$d/*.txt" > /dev/null || { echo "fw: no license texts in $d" >&2; exit 1; }
        install -D -m 664 -t "$dst/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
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

kmount=()
if [[ -n ${FUNEOS_AP80_KERNEL:-} ]]; then
    k=$(realpath "$FUNEOS_AP80_KERNEL")
    [[ -f $k/xImage && -f $k/report.txt ]] || { echo "fw: no xImage and report.txt in $k, run kernel/build.sh ap80" >&2; exit 1; }
    [[ $(md5sum < "$k/xImage" | cut -c1-32) == "$(sed -n 's/^xImage [0-9]* \([0-9a-f]*\)$/\1/p' "$k/report.txt")" ]] ||
        { echo "fw: $k/xImage is not the one in its report.txt" >&2; exit 1; }
    kmount=(-v "$k:/ap80-kernel:ro" -e FUNEOS_AP80_KERNEL=/ap80-kernel)
fi

run() {
    local c=()
    [[ $1 != verify || $3 != player ]] || c=(-v "$cache:/cache:ro" -e FUNEOS_CACHE=/cache
        -v "$(realpath "${FUNEOS_PLAYER_OUT:-$repo/player/out}"):/player-out:ro" -e FUNEOS_PLAYER_OUT=/player-out)
    "${pm[@]}" run --rm --network none -e SOURCE_DATE_EPOCH="$epoch" -v "$repo:/src:ro" -v "$work:/work" "${kmount[@]}" "${c[@]}" \
        "$image" bash /src/build/ap80/fw-in.sh "$@"
}

have_image() {
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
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
            player_files
            name=$(release_name) || exit 1
            rm -f "$work/out/$name" "$work/out/$name.sig"
        fi
        run pack /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    verify)
        [[ -n ${2:-} ]] || usage
        run verify /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    all)
        python3 "$repo/build/ap80/fbioctl.py" "$repo/kernel/patches/ap80-fb.patch" "$repo/player/board/ap80.h" || exit 1
        have_image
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
        "${pm[@]}" run --rm --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/seq.upt:ro" "$image" \
            bash /src/build/ap80/fw-in.sh seq /seq.upt "$2"
        ;;
    bins)
        [[ $# == 3 && -f $2 && -d $3 ]] || usage
        have_image
        "${pm[@]}" run --rm --network none -v "$repo:/src:ro" -v "$(realpath "$2"):/bins.upt:ro" \
            -v "$(realpath "$3"):/bins" "$image" bash /src/build/ap80/fw-in.sh bins /bins.upt "$2" /bins
        ;;
    *)
        usage
        ;;
esac
