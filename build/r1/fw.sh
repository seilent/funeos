#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
stock=${FUNEOS_R1_STOCK:-$repo/work/r1/stock-v1.6-r1.upt}
u=${FUNEOS_R1_UNPACK:-$repo/work/hiby-r1}
dir=${FUNEOS_R1_SCRATCH:-$work/r1-fw}
out=$work/out/r1.upt
image=funeos-fw:$(cat "$repo/build/lib/container/Containerfile" "$repo/build/lib/container/ubi-requirements.txt" "$repo/build/lib/container/sortdir.c" | sha256sum | cut -c1-12)
pm=(podman)
read -r -a sglob <<< "${FUNEOS_PODMAN_SUDO:-}"
spm=(sudo -n podman "${sglob[@]}")
read -r -a ctr <<< "${FUNEOS_PODMAN_RUN:-}"
if [[ -n ${FUNEOS_PODMAN_ROOT:-} ]]; then
    pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
    spm+=(--root "$FUNEOS_PODMAN_ROOT/root" --runroot "$FUNEOS_PODMAN_ROOT/root-run")
fi
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || { echo "fw-r1: SOURCE_DATE_EPOCH $epoch, want seconds" >&2; exit 2; }
mtd2=47185920
chunk=524288
ximax=4980736
load=80f00000
table=$repo/kernel/boards/r1/modules.tsv
kernel=${FUNEOS_R1_KERNEL:-${FUNEOS_KERNEL_OUT:-$repo-kernel-out}}
[[ ! -d $kernel ]] || kernel=$(cd "$kernel" && pwd)
ximg=${FUNEOS_R1_XIMAGE-kernel}
. "$repo/build/x1600/ksets.sh"
if [[ $ximg == stock ]]; then
    ksets=$(ksets_norm "${FUNEOS_R1_SETS-kernel,fb}")
else
    ksets=$(ksets_norm "${FUNEOS_R1_SETS-kernel,base,fb,aic,codec,remote}")
fi
shared=(usr/bin/funeos.sh usr/libexec/funeos-bounded.sh etc/init.d/S35_funeos_data etc/init.d/S92_03_start_music_player
    usr/libexec/funeos-bt/funeos-bt etc/funeos-bt/main.conf.in etc/funeos-bt/system.conf
    etc/funeos-bt/system.d/bluetooth.conf etc/funeos-bt/system.d/org.bluealsa.conf)
nvram=lib/firmware/wifi_bcm/nvram_ap6212a.txt
mtdtools=(flash_erase nandwrite nanddump ubiattach ubimkvol ubidetach)
coex=(btc_mode=1 btc_params8=0x4e20 btc_params1=0x7530)

die() {
    echo "fw-r1: $*" >&2
    exit 1
}

release_keys() {
    [[ $(cat "$1/seq") == 0 ]] && return 0
    [[ -f $1/con && $(cat "$1/con") == 1 ]] && die "release version (seq $(cat "$1/seq")) built with FUNEOS_CON=1"
    [[ -e $1/mips/funeos-con ]] && die "release version (seq $(cat "$1/seq")) with funeos-con in the player out"
    compgen -G "$repo/build/sign/fw-keys/*.pub" > /dev/null || die "release version (seq $(cat "$1/seq")) with no build/sign/fw-keys key"
    python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$1/mips/funeos" "$1/mips/funeos-fwsig" ||
        die "release version (seq $(cat "$1/seq")) with a test key in funeos or funeos-fwsig"
}

mtp_id() {
    sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$repo/player/board/r1.h"
}

usage() {
    cat >&2 <<EOF
usage: build/r1/fw.sh unpack
       build/r1/fw.sh pack
       build/r1/fw.sh verify
       build/r1/fw.sh all
       build/r1/fw.sh info IMG [DESCRIBE]
Stock image: \$FUNEOS_R1_STOCK (default work/r1/stock-v1.6-r1.upt), unpacked once to \$FUNEOS_R1_UNPACK
(default work/hiby-r1). Scratch: \$FUNEOS_R1_SCRATCH (default \$FUNEOS_WORK/r1-fw). Output: \$FUNEOS_WORK/out/r1.upt.
Kernel: \$FUNEOS_R1_XIMAGE kernel (default) takes the xImage of \$FUNEOS_R1_KERNEL (default the kernel/build.sh default
output), stock keeps the stock xImage. \$FUNEOS_R1_SETS (default kernel,base,fb,aic,codec,remote, with the stock xImage kernel,fb)
installs the sets of kernel/boards/r1/modules.tsv from \$FUNEOS_R1_KERNEL, each replaced stock module kept in
module_driver/vendor/; the stock xImage takes kernel,fb or nothing, empty keeps the stock modules.
EOF
    exit 2
}

field() {
    awk -v n="$2" -v k="$3" '$0 == "img_name=" n {f = 1; next} f && index($0, "img_name=") == 1 {exit} f && index($0, k "=") == 1 {print substr($0, length(k) + 2); exit}' "$1"
}

walk() {
    local o=$1 name=$2 dst=$3 sum size list pre num part want have
    sum=$(field "$o/ota_update.in" "$name" img_md5)
    size=$(field "$o/ota_update.in" "$name" img_size)
    list=$o/ota_md5_$name.$sum
    [[ -n $sum && -f $list ]] || die "$name: no md5 list"
    pre=$sum
    num=1
    : > "$dst"
    while :; do
        part=$o/$name.$(printf %04d $((num - 1))).$pre
        [[ -f $part ]] || break
        want=$(sed -n "${num}p" "$list")
        have=$(md5sum < "$part" | cut -c1-32)
        [[ $want == "$have" ]] || die "$name chunk $num md5 $have, list $want"
        cat "$part" >> "$dst"
        pre=$have
        num=$((num + 1))
    done
    (( num - 1 == $(wc -l < "$list") )) || die "$name used $((num - 1)) of $(wc -l < "$list") chunks"
    [[ $(md5sum < "$dst" | cut -c1-32) == "$sum" && $(stat -c %s "$dst") == "$size" ]] || die "$name whole md5 or size"
    echo "fw-r1: $name chain $((num - 1)) chunks md5 $sum size $size"
}

within() {
    [[ $1 == "$2" || $1 == "$2"/* || $2 == "$1"/* ]]
}

scratch_check() {
    local s p
    s=$(realpath -m "$dir")
    for p in "$repo/work/r1" "$repo/work/hiby-r1" "$u"; do
        ! within "$s" "$(realpath -m "$p")" || die "scratch $s is, holds or is inside $p"
    done
    [[ ! -d $s || -z $(find "$s" -name '*.upt' -print -quit) ]] || die "scratch $s holds an .upt file"
}

unpack_check() {
    local o=$u/iso/ota_v0 f name sum size
    [[ -d $u/rootfs && -f $u/xImage && -f $u/rootfs.squashfs && -f $o/ota_update.in ]] ||
        die "no stock unpack in $u, run build/r1/fw.sh unpack"
    mkdir -p "$dir"
    f=$dir/unpack.check
    for name in xImage rootfs.squashfs; do
        walk "$o" "$name" "$f"
        sum=$(field "$o/ota_update.in" "$name" img_md5)
        size=$(field "$o/ota_update.in" "$name" img_size)
        [[ $(md5sum < "$u/$name" | cut -c1-32) == "$sum" && $(stat -c %s "$u/$name") == "$size" ]] ||
            die "$u/$name differs from $o/ota_update.in, the stock unpack is not stock"
    done
    rm -f "$f"
    echo "fw-r1: stock unpack $u as $o/ota_update.in"
}

module_report() {
    if [[ $1 == out:r1/* ]]; then
        echo "$kernel/r1/report.txt"
    else
        echo "$kernel/report.txt"
    fi
}

vermagic() {
    tr '\0' '\n' < "$1" | sed -n 's/^vermagic=//p'
}

ximage() {
    if [[ $ximg == stock ]]; then
        echo "$u/xImage"
    else
        echo "$kernel/xImage"
    fi
}

uimage_check() {
    local x=$1 h size
    h=$(od -An -tx1 -N24 "$x" | tr -d ' \n')
    size=$(stat -c %s "$x")
    [[ ${h:0:8} == 27051956 ]] || die "$x is not a uImage"
    (( 16#${h:24:8} + 64 == size )) || die "$x uImage data size $((16#${h:24:8})), file $size bytes"
    [[ ${h:32:8} == "$load" && ${h:40:8} == "$load" ]] || die "$x load ${h:32:8} entry ${h:40:8}, want $load"
    (( size <= ximax )) || die "$x $size bytes, the R1 limit is $ximax"
}

kernel_check() {
    local want have f set module vendor file src
    want=$(head -n 1 "$u/rootfs/module_driver/lcd_lg35583.sh")
    [[ $want == "insmod lcd_lg35583.ko "* &&
        $(grep -cF "$want" "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh") == 2 ]] ||
        die "build/r1/rootfs/module_driver/lcd_lg35583.sh does not load the panel as the stock lcd_lg35583.sh"
    [[ $ximg == stock || $ximg == kernel ]] || die "FUNEOS_R1_XIMAGE '$ximg', want stock or kernel"
    if [[ $ximg == stock ]]; then
        [[ -z $ksets || ,$ksets, == ,kernel,fb, || ,$ksets, == ,fb,kernel, ]] ||
            die "FUNEOS_R1_SETS '$ksets' with the stock xImage, which takes kernel,fb or nothing"
    fi
    [[ -f $(ximage) ]] || die "no $(ximage), run kernel/build.sh all (FUNEOS_R1_XIMAGE=stock for the stock kernel)"
    uimage_check "$(ximage)"
    [[ -n $ksets || $ximg == kernel ]] || return 0
    [[ ,$ksets, == *,kernel,* ]] || die "FUNEOS_R1_SETS '$ksets' has no kernel set"
    [[ ,$ksets, != *,cpufreq,* || ${FUNEOS_R1_CPUFREQ:-} == 1 ]] ||
        die "FUNEOS_R1_SETS '$ksets' has the cpufreq set, which hung the R1 (FUNEOS_R1_CPUFREQ=1 to pack it anyway)"
    for f in etc/init.d/S21mount_ubifs:4b52acacb89452b916bc81b94420e8b9 usr/bin/mount_ubifs.sh:d6fc73f39cb43dac2b477bc214817bc5; do
        have=$(md5sum < "$u/rootfs/${f%%:*}" | cut -c1-32)
        [[ $have == "${f#*:}" ]] || die "stock ${f%%:*} md5 $have, the kernel set is built for ${f#*:}"
    done
    [[ -f $kernel/report.txt && -f $kernel/r1/report.txt ]] ||
        die "no report.txt or r1/report.txt in $kernel, run kernel/build.sh all (FUNEOS_R1_SETS= for the stock modules)"
    want=$("$repo/kernel/build.sh" hash)
    for f in report.txt r1/report.txt; do
        have=$(awk '$1 == "tree" {print $2}' "$kernel/$f")
        [[ $have == "$want" ]] || die "kernel $kernel/$f built from kernel/ tree $have, this tree is $want"
    done
    if [[ $ximg == kernel ]]; then
        want=$(awk '$1 == "xImage" {print $3}' "$kernel/report.txt")
        have=$(md5sum < "$kernel/xImage" | cut -c1-32)
        [[ $have == "$want" ]] || die "kernel $kernel xImage md5 $have, report.txt has $want"
    fi
    want=$(awk '$1 == "stock" && $2 == "xImage" {print $3}' "$kernel/r1/report.txt")
    have=$(md5sum < "$u/xImage" | cut -c1-32)
    [[ $have == "$want" ]] || die "kernel $kernel was checked against the stock R1 xImage $want, the unpack has $have"
    ksets_check "$table" "$kernel/r1/sets-need.txt" "$ksets"
    while IFS=$'\t' read -r set module vendor file src; do
        [[ $src != kernel/rootfs/module_driver/soc_msc.sh ]] ||
            die "$table $file: kernel/rootfs/module_driver/soc_msc.sh is the V1 one, the R1 loads kernel/boards/r1/rootfs/module_driver/soc_msc.sh"
        [[ $module != - ]] || continue
        [[ $src == out:modules/$module.ko || $src == out:r1/modules/$module.ko ]] ||
            die "$table $file: module $module from $src, want out:modules/ or out:r1/modules/"
        want=$(awk -v m="$module.ko" '$1 == "module" && $2 == m {print $3}' "$(module_report "$src")")
        have=$(md5sum < "$kernel/${src#out:}" | cut -c1-32)
        [[ -n $want && $have == "$want" ]] || die "$kernel/${src#out:} md5 $have, $(module_report "$src") has '$want'"
        if [[ $vendor != - ]]; then
            want=$(vermagic "$u/rootfs/$vendor")
            have=$(vermagic "$kernel/${src#out:}")
            [[ -n $want && $have == "$want" ]] || die "$module.ko vermagic '$have', the stock R1 module has '$want'"
        fi
    done < <(ksets_rows "$table" "$ksets")
}

kernel_files() {
    local g=$dir/kgen set module vendor file src from
    rm -rf "$g"
    [[ -n $ksets || $ximg == kernel ]] || return 0
    while IFS=$'\t' read -r set module vendor file src; do
        case $src in
            out:*) from=$kernel/${src#out:} ;;
            kernel/*) from=$repo/$src ;;
            *) die "$table $file: source $src" ;;
        esac
        [[ -f $from ]] || die "$table $file: no $from"
        install -D -m "$( [[ -x $from ]] && echo 775 || echo 664)" "$from" "$g/$file"
        if [[ $vendor != - ]]; then
            [[ -f $u/rootfs/$vendor ]] || die "$table $file: no stock $vendor"
            install -D -m 664 "$u/rootfs/$vendor" "$g/module_driver/vendor/$(basename "$vendor")"
        fi
    done < <(ksets_rows "$table" "$ksets")
    mkdir -p "$g/etc"
    {
        awk '$1 == "tree"' "$kernel/report.txt"
        if [[ $ximg == stock ]]; then
            echo "xImage $(md5sum < "$u/xImage" | cut -c1-32) stock"
        else
            awk '$1 == "uname"' "$kernel/report.txt"
            echo "xImage $(md5sum < "$kernel/xImage" | cut -c1-32)"
        fi
        while IFS=$'\t' read -r set module vendor file src; do
            [[ $module == - ]] || awk -v m="$module.ko" '$1 == "module" && $2 == m' "$(module_report "$src")"
        done < <(ksets_rows "$table" "$ksets")
        echo "sets ${ksets//,/ }"
        ksets_rows "$table" "$ksets" |
            awk -F'\t' '$1 != "base" && $1 != "kernel" && $4 ~ /^module_driver\/[^\/]*\.sh$/ {print "script", substr($4, 15)}'
    } > "$g/etc/funeos-kernel"
}

release() {
    local m
    for m in $(awk -v d="$1/" 'index($2, d) == 1 {print $2}' /proc/mounts | LC_ALL=C sort -r); do
        sudo -n umount "$m"
    done
}

iso_mount() {
    mkdir -p "$2"
    sudo -n mount -o loop,ro "$1" "$2"
}

cmd_unpack() {
    local m=$dir/mnt n=$u.new
    [[ ! -e $u ]] || die "$u exists, it is never rebuilt or removed by this script"
    [[ ! -e $n ]] || die "$n exists from an earlier unpack, remove it by hand"
    [[ -f $stock ]] || die "no stock image $stock"
    release "$dir"
    mkdir -p "$n"
    iso_mount "$stock" "$m"
    cp -r "$m" "$n/iso"
    sudo -n umount "$m"
    chmod -R u+w "$n/iso"
    walk "$n/iso/ota_v0" xImage "$n/xImage"
    walk "$n/iso/ota_v0" rootfs.squashfs "$n/rootfs.squashfs"
    sudo -n unsquashfs -q -d "$n/rootfs" "$n/rootfs.squashfs"
    mv "$n" "$u"
    echo "fw-r1: unpacked $stock ($(md5sum < "$stock" | cut -c1-32)) to $u"
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/r1 bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} g=$dir/gen d f
    local mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out} id mtd bb
    local fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf" "$o/fonts/selawksl.ttf"
        "$o/fonts/OFL.txt"
        "$o"/fonts/NotoSansArabic-*.ttf "$o"/fonts/NotoSansHebrew-*.ttf "$o/fonts/NotoSansArabic-OFL.txt"
        "$o/fonts/NotoSansHebrew-OFL.txt")
    for f in "$o/mips/funeos" "$o/mips/funeos-fbmsg" "$o/mips/funeos-fatck" "$o/mips/funeos-syncfs" \
        "$o/mips/funeos-fwsig" "$o/seq" "${fonts[@]}" \
        "$o/ca/ca.der" "$o/ca/ca.idx"; do
        [[ -f $f ]] || die "no $f, run BOARD=r1 player/build.sh mips"
    done
    release_keys "$o"
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad ]] || die "no Bluetooth build in $bt/bin, run player/bt/build.sh"
    FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    [[ -f $mtp/mips/umtprd ]] || die "no $mtp/mips/umtprd, run player/mtp/build.sh mips"
    id=$(mtp_id)
    [[ -n $id ]] || die "no kMtpId in player/board/r1.h"
    awk -F: -v id="$id" '$1 == "mtp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/passwd" ||
        die "uid $id or the name mtp is taken in the stock /etc/passwd"
    awk -F: -v id="$id" '$1 == "mtp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/group" ||
        die "gid $id or the name mtp is taken in the stock /etc/group"
    rm -rf "$g"
    install -D -m 775 -t "$g/usr/bin" "$o/mips/funeos" "$o/mips/funeos-fbmsg" "$o/mips/funeos-fatck" \
        "$o/mips/funeos-syncfs" "$o/mips/funeos-fwsig"
    if [[ -f $o/con && $(cat "$o/con") == 1 ]]; then
        [[ -f $o/mips/funeos-con ]] || die "FUNEOS_CON=1 build with no $o/mips/funeos-con"
        grep -qaF FUNECON_FD_CON_HELPER "$o/mips/funeos-con" || die "funeos-con carries no FD_CON tag"
        ! grep -qaF -- --test-serve "$o/mips/funeos-con" || die "funeos-con carries the --test-serve seam"
        grep -qaF FUNECON_FD_CON_PLAYER "$o/mips/funeos" || die "FUNEOS_CON=1 player carries no FD_CON tag"
        install -D -m 775 "$o/mips/funeos-con" "$g/usr/bin/funeos-con"
    fi
    install -D -m 664 -t "$g/usr/share/funeos/fonts" "${fonts[@]}"
    install -D -m 664 -t "$g/usr/share/funeos" "$o/ca/ca.der" "$o/ca/ca.idx"
    install -D -m 664 -t "$g/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    mkdir -p "$g/etc/funeos"
    "$repo/build/lib/vfatopts.sh" r1 > "$g/etc/funeos/vfat.opts"
    install -m 664 "$o/seq" "$g/etc/funeos/seq"
    md5sum < "$o/mips/funeos" | cut -c1-32 > "$g/etc/funeos/build"
    chmod 664 "$g/etc/funeos/build"
    "$repo/build/lib/vfatopts.sh" r1 group > "$g/etc/funeos/card.opts"
    install -m 664 "$u/rootfs/etc/logo.jpeg" "$g/etc/funeos/logo-stock.jpeg"
    install -D -m 775 -t "$g/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad"
    "$repo/build/lib/svcpack.sh" pack r1 "$o" "$g"
    install -D -m 775 -t "$g/usr/bin" "$mtp/mips/umtprd"
    mtd=$("$repo/build/pkg/mtd-utils.sh" | tail -n 1) || die "build/pkg/mtd-utils.sh failed"
    for f in "${mtdtools[@]}"; do
        [[ -f $u/rootfs/usr/sbin/$f ]] || die "no stock usr/sbin/$f"
        install -D -m 775 "$mtd/$f" "$g/usr/sbin/$f"
    done
    bb=$(BOARD=r1 FUNEOS_BUSYBOX_STOCK=$u/rootfs/bin/busybox "$repo/build/pkg/busybox.sh" mips) ||
        die "build/pkg/busybox.sh mips failed"
    bb=${bb%/bin}
    install -D -m 755 "$bb/bin/busybox" "$g/bin/busybox"
    { cat "$u/rootfs/etc/passwd"; echo "mtp:x:$id:$id:mtp:/:/bin/false"; } > "$g/etc/passwd"
    { cat "$u/rootfs/etc/group"; echo "mtp:x:$id:"; } > "$g/etc/group"
    chmod 664 "$g/etc/passwd" "$g/etc/group"
    sudo -n awk -F: -v OFS=: '$2 == "" {$2 = "*"} {print}' "$u/rootfs/etc/shadow" > "$g/etc/shadow"
    chmod 600 "$g/etc/shadow"
    for d in "$o/licenses" "$o/audio/r1/licenses" "$bt/licenses" "$mtp/licenses" "$mtd/licenses"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        install -D -m 664 -t "$g/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
    install -m 664 "$bb/LICENSE" "$g/usr/share/doc/funeos/licenses/busybox.txt"
    [[ -f $u/rootfs/$nvram ]] || die "no stock $nvram"
    install -D -m 664 "$u/rootfs/$nvram" "$g/$nvram"
    for f in "${coex[@]}"; do
        grep -q "^${f%%=*}=" "$g/$nvram" || printf '%s\r\n' "$f" >> "$g/$nvram"
    done
}

sources() {
    local p
    for p in "${shared[@]}"; do
        echo "$repo/build/rootfs $p player"
    done
    (cd "$repo/build/x1600/rootfs" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) |
        sed "s|^|$repo/build/x1600/rootfs |; s|$| x1600|"
    (cd "$repo/build/r1/rootfs" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$repo/build/r1/rootfs |; s|$| r1|"
    (cd "$dir/gen" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$dir/gen |; s|$| build|"
    if [[ -d $dir/kgen ]]; then
        (cd "$dir/kgen" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$dir/kgen |; s|$| kernel|"
    fi
}

cmd_pack() {
    local stage=$dir/stage iso=$dir/isotree p t from base src d part parts mode
    kernel_check
    player_files
    kernel_files
    release "$dir"
    sudo -n rm -rf "$stage" "$iso"
    sudo -n cp -a "$u/rootfs" "$stage"
    : > "$dir/r1.deleted"
    while IFS= read -r p; do
        [[ -n $p ]] || continue
        [[ $p != /* && /$p/ != */../* && /$p/ != */./* ]] || die "delete path $p is not a plain relative path"
        [[ -e $stage/$p || -L $stage/$p ]] || die "delete path $p is not in the stock rootfs"
        [[ ! -L $(dirname "$stage/$p") ]] || die "delete path $p crosses a symlink"
        (cd "$stage" && sudo -n find "./$p" -printf '%p %y\n') >> "$dir/r1.deleted"
        sudo -n rm -rf "${stage:?}/$p"
    done < "$repo/build/r1/stock.delete"
    : > "$dir/r1.overlay"
    while read -r base p from; do
        src=$base/$p
        awk -v p="./$p" '$1 == p || index($1, p "/") == 1 {exit 1}' "$dir/r1.deleted" || die "overlay path $p is deleted"
        awk -v p="./$p" '$1 == p {exit 1}' "$dir/r1.overlay" || die "overlay path $p is in more than one source"
        d=$stage
        IFS=/ read -ra parts <<< "$(dirname "$p")"
        for part in "${parts[@]}"; do
            [[ $part == . ]] && continue
            d=$d/$part
            [[ ! -L $d ]] || die "overlay path $p crosses symlink ${d#"$stage"}"
            if [[ ! -d $d ]]; then
                mode=775
                [[ ${d#"$stage/"} == usr/libexec/funeos-svc* ]] && mode=755
                sudo -n install -d -m "$mode" -o 0 -g 0 "$d"
                echo ".${d#"$stage"} d $mode $from" >> "$dir/r1.overlay"
            fi
        done
        [[ ! -L $stage/$p && ! -d $stage/$p ]] || die "overlay path $p replaces a symlink or directory"
        mode=664
        [[ -x $src ]] && mode=775
        [[ $p == usr/libexec/funeos-svc/* ]] && mode=$((mode == 775 ? 755 : 644))
        [[ $p == etc/shadow ]] && mode=600
        [[ $p == bin/busybox ]] && mode=755
        sudo -n install -m "$mode" -o 0 -g 0 "$src" "$stage/$p"
        echo "./$p f $mode $from" >> "$dir/r1.overlay"
    done < <(sources)
    : > "$dir/r1.modes"
    while IFS= read -r p; do
        sudo -n chmod u-s,g-s "$stage/$p"
        echo "$p $(sudo -n stat -c %a "$stage/$p")" >> "$dir/r1.modes"
    done < <(cd "$stage" && sudo -n find . -perm /6000 | LC_ALL=C sort)
    t=$dir/rootfs.new
    sudo -n rm -f "$t"
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
    "${spm[@]}" image exists "$image" || "${pm[@]}" save "$image" | "${spm[@]}" load -q > /dev/null
    sudo -n find "$stage" -exec touch -h -d "@$epoch" {} +
    "${spm[@]}" run --rm "${ctr[@]}" --network none -v "$dir:/w" "$image" mksquashfs /w/stage /w/rootfs.new -comp lzo \
        -b 131072 -noappend -no-xattrs -quiet -no-progress -all-time "$epoch" -mkfs-time "$epoch" > /dev/null
    sudo -n chown "$(id -u):$(id -g)" "$t"
    (( $(stat -c %s "$t") <= mtd2 )) || die "rootfs $(stat -c %s "$t") bytes, mtd2 holds $mtd2"
    mkdir -p "$iso/ota_v0"
    chain() {
        local name=$1 file=$2 md5 first next part
        md5=$(md5sum < "$file" | cut -c1-32)
        first=$md5
        (cd "$iso/ota_v0" && split -d -a 4 -b "$chunk" "$file" "$name.")
        : > "$iso/ota_v0/ota_md5_$name.$first"
        for part in $(cd "$iso/ota_v0" && ls "$name".[0-9][0-9][0-9][0-9] | LC_ALL=C sort); do
            next=$(md5sum < "$iso/ota_v0/$part" | cut -c1-32)
            echo "$next" >> "$iso/ota_v0/ota_md5_$name.$first"
            mv "$iso/ota_v0/$part" "$iso/ota_v0/$part.$md5"
            md5=$next
        done
        printf 'img_type=%s\nimg_name=%s\nimg_size=%s\nimg_md5=%s\n\n' "$3" "$name" "$(stat -c %s "$file")" "$first"
    }
    {
        printf 'ota_version=0\n\n'
        chain xImage "$(ximage)" kernel
        chain rootfs.squashfs "$t" rootfs
    } > "$iso/ota_v0/ota_update.in"
    cp "$u/iso/ota_v0/ota_v0.ok" "$iso/ota_v0/ota_v0.ok"
    cp "$u/iso/ota_config.in" "$iso/ota_config.in"
    mkdir -p "$(dirname "$out")"
    rm -f "$dir/r1.iso"
    find "$iso" -exec touch -h -d "@$epoch" {} +
    "${pm[@]}" run --rm --network none -v "$dir:/w" "$image" xorriso -as mkisofs -quiet -J -r -V CDROM -sysid LINUX \
        --modification-date="$(date -u -d "@$epoch" +%Y%m%d%H%M%S00)" --set_all_file_dates set_to_mtime \
        -o /w/r1.iso /w/isotree
    mv "$dir/r1.iso" "$out"
    echo "fw-r1: $out $ximg kernel${ksets:+ sets $ksets}, rootfs $(stat -c %s "$t") of $mtd2 bytes, md5 $(md5sum < "$out" | cut -c1-32)"
}

listing() {
    (cd "$1" && sudo -n find . -printf '%p\t%y\t%m\t%U\t%G\t%s\t%n\t%l\n' | LC_ALL=C sort) > "$2.list"
    (cd "$1" && sudo -n find . -type f -print0 | LC_ALL=C sort -z | sudo -n xargs -0 sha256sum) > "$2.sha"
}

cmd_verify() {
    local bad s92 p type mode from base want have got id faces f
    t=$dir/verify
    [[ -f $out ]] || die "no $out, run build/r1/fw.sh pack"
    kernel_check
    have=
    [[ ! -f $dir/kgen/etc/funeos-kernel ]] ||
        have=$(awk '$1 == "sets" {$1 = ""; print substr($0, 2)}' "$dir/kgen/etc/funeos-kernel" | tr ' ' ,)
    [[ $have == "$ksets" ]] || die "$out packed with sets '$have', FUNEOS_R1_SETS gives '$ksets'"
    release "$dir"
    sudo -n rm -rf "$t"
    mkdir -p "$t/iso" "$t/rs" "$t/rn"
    trap 'release "$dir"' EXIT
    iso_mount "$out" "$t/iso"
    files() { (cd "$1" && find . -type f | sed -E 's/\.[0-9a-f]{32}$//; s/\.[0-9]{4}$/.N/' | LC_ALL=C sort -u); }
    diff <(files "$u/iso") <(files "$t/iso") || die "iso file set differs from stock"
    cmp -s "$u/iso/ota_config.in" "$t/iso/ota_config.in" && cmp -s "$u/iso/ota_v0/ota_v0.ok" "$t/iso/ota_v0/ota_v0.ok" ||
        die "ota_config.in or ota_v0.ok differs from stock"
    mask() {
        if [[ $ximg == stock ]]; then
            sed -E '/^img_name=rootfs/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"
        else
            sed -E '/^img_name=(rootfs|xImage)/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"
        fi
    }
    diff <(mask "$u/iso/ota_v0/ota_update.in") <(mask "$t/iso/ota_v0/ota_update.in") ||
        die "ota_update.in differs from stock beyond the rootfs and kernel size and md5"
    echo "fw-r1: iso file set, ota_config.in, ota_v0.ok and ota_update.in as stock"
    walk "$t/iso/ota_v0" xImage "$t/xImage"
    walk "$t/iso/ota_v0" rootfs.squashfs "$t/rootfs.squashfs"
    cmp -s "$t/xImage" "$(ximage)" || die "xImage differs from $(ximage)"
    uimage_check "$t/xImage"
    (( $(stat -c %s "$t/rootfs.squashfs") <= mtd2 )) || die "rootfs above $mtd2 bytes"
    sb() { od -An -tu2 -j20 -N2 "$1" | tr -d ' '; od -An -tu4 -j12 -N4 "$1" | tr -d ' '; }
    [[ $(sb "$t/rootfs.squashfs") == "$(sb "$u/rootfs.squashfs")" ]] || die "squashfs compression or block size differs from stock"
    echo "fw-r1: xImage as $(ximage) ($(md5sum < "$t/xImage" | cut -c1-8)), load and entry 0x$load, rootfs $(stat -c %s "$t/rootfs.squashfs") of $mtd2 bytes, $((mtd2 - $(stat -c %s "$t/rootfs.squashfs"))) left, lzo 128 KiB as stock"
    sudo -n mount -t squashfs -o loop,ro "$u/rootfs.squashfs" "$t/rs"
    sudo -n mount -t squashfs -o loop,ro "$t/rootfs.squashfs" "$t/rn"
    listing "$t/rs" "$t/orig"
    listing "$t/rn" "$t/r1"
    { awk '{print $1}' "$dir/r1.overlay"; sed 's/ [^ ]*$//' "$dir/r1.deleted" "$dir/r1.modes"; } > "$t/files"
    while IFS= read -r p; do
        while [[ $p != . ]]; do
            p=$(dirname "$p")
            echo "$p"
        done
    done < "$t/files" | LC_ALL=C sort -u > "$t/parents"
    lines() { { diff "$1" "$2" || true; } | { grep -E '^[<>]' || true; }; }
    mask_list() {
        awk -F'\t' -v OFS='\t' 'FILENAME == ARGV[1] {p[$0] = 1; next} $2 == "d" {$6 = "*"} ($1 in p) {$7 = "*"} {print}' \
            "$t/parents" "$1"
    }
    unexpected() {
        lines "$1" "$2" | awk -v col="$3" '
            FILENAME == ARGV[1] {f[$0] = 1; next}
            {line = substr($0, 3); split(line, a, "\t"); path = col == "sha" ? substr(line, 67) : a[1]}
            !(path in f) {print}' "$t/files" -
    }
    bad=$(
        unexpected <(mask_list "$t/orig.list") <(mask_list "$t/r1.list") list
        unexpected "$t/orig.sha" "$t/r1.sha" sha
        while read -r p type mode from; do
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5}' "$t/r1.list")
            [[ $got == "$type $mode 0 0" ]] || echo "overlay $p: image has '$got', expected '$type $mode 0 0'"
        done < "$dir/r1.overlay"
        while read -r base p from; do
            want=$(sha256sum < "$base/$p" | cut -c1-64)
            have=$(awk -v p="./$p" '$2 == p {print $1}' "$t/r1.sha")
            [[ $have == "$want" ]] || echo "overlay $p: image sha256 '$have', source '$want'"
        done < <(sources)
        while IFS= read -r p; do
            type=${p##* }
            p=${p% *}
            awk -F'\t' -v p="$p" -v t="$type" '$1 == p && $2 == t {f = 1} END {exit !f}' "$t/orig.list" ||
                echo "deleted $p: not a $type in stock"
            ! awk -F'\t' -v p="$p" '$1 == p {f = 1} END {exit !f}' "$t/r1.list" || echo "deleted $p: still in the image"
        done < "$dir/r1.deleted"
        while IFS= read -r p; do
            mode=${p##* }
            p=${p% *}
            from=$(awk -F'\t' -v p="$p" '$1 == p {print $3}' "$t/orig.list")
            want=$(awk -F'\t' -v p="$p" -v m="$mode" '$1 == p {print $2, m, $4, $5, $6}' "$t/orig.list")
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5, $6}' "$t/r1.list")
            [[ -n $from && $mode == "$(printf %o $((8#$from & 8#1777)))" && $got == "$want" ]] ||
                echo "mode $p: image has '$got', stock mode '$from' without setuid and setgid is not '$mode'"
            sum() { awk -v p="$p" 'substr($0, 67) == p {print substr($0, 1, 64)}' "$1"; }
            [[ $(sum "$t/orig.sha") == "$(sum "$t/r1.sha")" ]] || echo "mode $p: content differs from stock"
        done < "$dir/r1.modes"
    )
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "image differs from stock beyond its overlay and deletes"; }
    echo "fw-r1: rootfs vs stock: $(wc -l < "$t/r1.list") entries, $(wc -l < "$dir/r1.overlay") overlay entries," \
        "$(wc -l < "$dir/r1.deleted") deleted, $(wc -l < "$dir/r1.modes") modes, nothing else changed"
    python3 "$repo/build/lib/rootset.py" "$u/rootfs" "$t" r1 "$dir/r1.deleted" "$dir/r1.overlay"
    "$repo/build/lib/svcpack.sh" verify r1 "${FUNEOS_PLAYER_OUT:-$repo/player/out}/r1" "$t/rn"
    [[ $(sudo -n cat "$t/rn/etc/funeos/seq") == 0 ]] || ! sudo -n test -e "$t/rn/usr/bin/funeos-con" ||
        die "release image (seq $(sudo -n cat "$t/rn/etc/funeos/seq")) packs usr/bin/funeos-con"
    bad=$(sudo -n find "$t/rn" -perm /6000 -printf '/%P\n')
    [[ -z $bad ]] || die "setuid or setgid in the image: $(echo $bad)"
    grep -qxE 'Xattrs are not stored|Number of xattr ids 0' <<< "$(sudo -n unsquashfs -s "$t/rootfs.squashfs")" || die "xattrs in the image"
    sudo -n awk -F: '$1 == "root" {r = $2 ~ /^[*!]/} $2 == "" {e = 1} END {exit e || !r}' "$t/rn/etc/shadow" ||
        die "/etc/shadow leaves root unlocked or a password empty"
    sudo -n awk -F: '$2 != "x" {f = 1} END {exit f}' "$t/rn/etc/passwd" || die "/etc/passwd holds a password field other than x"
    echo "fw-r1: no setuid or setgid files ($(wc -l < "$dir/r1.modes") stripped from stock), no xattrs, root password locked"
    s92=$(sudo -n cat "$t/rn/etc/init.d/S92_03_start_music_player" "$t/rn/etc/funeos/board")
    grep -qF '( setsid /usr/bin/funeos.sh' <<< "$s92" && grep -qx r1 <<< "$s92" ||
        die "S92 does not start the launcher with the r1 board"
    sudo -n grep -qF '"$r/usr/bin/adbon"' "$t/rn/usr/bin/funeos.sh" || die "the launcher does not start adb"
    [[ -z $(sudo -n find "$t/rn/etc/init.d" -maxdepth 1 -name 'S92*' ! -name S92_03_start_music_player) ]] ||
        die "another S92 script"
    for p in usr/bin/adbon etc/init.d/adb/S440adb sbin/adbserver.sh usr/bin/adbd usr/bin/bootmode.sh usr/bin/funeos \
        usr/bin/funeos-fbmsg usr/bin/funeos-fatck usr/bin/funeos-syncfs usr/bin/funeos-fwsig bin/kill sbin/reboot \
        sbin/poweroff usr/bin/tail usr/bin/umtprd usr/libexec/funeos-wifi/funeos-wifi \
        usr/libexec/funeos-wifi/udhcpc.script usr/libexec/funeos-cardfw; do
        sudo -n test -x "$t/rn/$p" || die "$p not executable in the image"
    done
    id=$(mtp_id)
    sudo -n grep -qx "mtp:x:$id:$id:mtp:/:/bin/false" "$t/rn/etc/passwd" && sudo -n grep -qx "mtp:x:$id:" "$t/rn/etc/group" ||
        die "no mtp user and group $id in the image"
    [[ $(sudo -n awk -F: -v id="$id" '$3 == id' "$t/rn/etc/passwd" "$t/rn/etc/group" | wc -l) == 2 ]] ||
        die "id $id is used more than once in /etc/passwd or /etc/group"
    [[ $(sudo -n cat "$t/rn/etc/funeos/vfat.opts") == "$("$repo/build/lib/vfatopts.sh" r1)" ]] ||
        die "vfat.opts differs from kVfatData"
    [[ $(sudo -n cat "$t/rn/etc/funeos/seq") == "$(cat "${FUNEOS_PLAYER_OUT:-$repo/player/out}/r1/seq")" ]] ||
        die "/etc/funeos/seq differs from the player build"
    [[ $(sudo -n cat "$t/rn/etc/funeos/build") == "$(sudo -n md5sum < "$t/rn/usr/bin/funeos" | cut -c1-32)" ]] ||
        die "/etc/funeos/build is not the md5 of usr/bin/funeos"
    [[ $(sudo -n cat "$t/rn/etc/funeos/card.opts") == "$("$repo/build/lib/vfatopts.sh" r1 group)" ]] ||
        die "card.opts differs from kCardGroup"
    sudo -n "$repo/build/lib/buscheck.sh" "$t/rn/etc/funeos-bt" || die "the system bus policy lets another uid in"
    for mo in "$("$repo/build/lib/vfatopts.sh" r1)" "$("$repo/build/lib/vfatopts.sh" r1 group)"; do
        [[ ,$mo, == *,gid=$id,* && ,$mo, == *,fmask=0007,* && ,$mo, == *,dmask=0007,* && ,$mo, == *,noatime,* ]] ||
            die "the card mount options $mo do not carry gid=$id, fmask=0007, dmask=0007 and noatime"
    done
    [[ ,$("$repo/build/lib/vfatopts.sh" r1 group), == *,nodelayed_meta,* ]] ||
        die "card.opts does not turn exFAT delayed metadata off"
    [[ ,$("$repo/build/lib/vfatopts.sh" r1), != *,nodelayed_meta,* ]] || die "vfat.opts carries nodelayed_meta, vfat refuses it"
    echo "fw-r1: S92 starts funeos.sh, the launcher runs adbon first, adb and recovery tools in place"
    faces=$(sed -n 's/^const char\* kFaceFiles\[Fonts::kPrimFaces\] = {\(.*\)};$/\1/p' "$repo/player/gfx/font.cpp" | tr -d '",')
    [[ -n $faces ]] || die "no kFaceFiles list in player/gfx/font.cpp"
    for f in $faces; do
        sudo -n test -s "$t/rn/usr/share/funeos/fonts/$f" || die "usr/share/funeos/fonts/$f, a face Fonts::open needs, is not in the image"
    done
    echo "fw-r1: usr/share/funeos/fonts holds the player's faces $faces"
    for f in "${mtdtools[@]}"; do
        sudo -n cmp -s "$t/rn/usr/sbin/$f" "$dir/gen/usr/sbin/$f" || die "usr/sbin/$f is not the build/pkg/mtd-utils.sh one"
        ! sudo -n cmp -s "$t/rn/usr/sbin/$f" "$u/rootfs/usr/sbin/$f" || die "usr/sbin/$f is the stock one"
        echo "fw-r1: usr/sbin/$f mtd-utils $(sudo -n md5sum < "$t/rn/usr/sbin/$f" | cut -c1-32)"
    done
    sudo -n cmp -s "$t/rn/bin/busybox" "$dir/gen/bin/busybox" || die "bin/busybox is not the build/pkg/busybox.sh one"
    ! sudo -n cmp -s "$t/rn/bin/busybox" "$u/rootfs/bin/busybox" || die "bin/busybox is the stock one"
    sudo -n python3 "$repo/build/lib/bblinks.py" "$t/rs" "$t/rn" || die "a stock busybox link does not reach an applet"
    echo "fw-r1: bin/busybox busybox.sh mips $(sudo -n md5sum < "$t/rn/bin/busybox" | cut -c1-32)"
    sudo -n cmp -s "$t/rn/usr/bin/bootmode.sh" "$repo/build/x1600/rootfs/usr/bin/bootmode.sh" ||
        die "usr/bin/bootmode.sh is not the build/x1600/rootfs one"
    for f in "${coex[@]}"; do
        [[ $(sudo -n grep -c "^${f%%=*}=" "$t/rn/$nvram") == 1 ]] && sudo -n grep -qx "$f"$'\r' "$t/rn/$nvram" ||
            die "$nvram does not hold exactly one $f"
    done
    echo "fw-r1: $nvram holds ${coex[*]}"
    sudo -n cmp -s "$t/rn/etc/init.d/S11jpeg_display_shell" "$repo/build/x1600/rootfs/etc/init.d/S11jpeg_display_shell" ||
        die "etc/init.d/S11jpeg_display_shell is not the build/x1600/rootfs one"
    for p in etc/logo1.jpeg etc/logo2.jpeg; do
        ! sudo -n test -e "$t/rn/$p" || die "$p in the image"
    done
    sudo -n cmp -s "$t/rn/etc/funeos/logo-stock.jpeg" "$u/rootfs/etc/logo.jpeg" ||
        die "etc/funeos/logo-stock.jpeg is not the stock etc/logo.jpeg"
    echo "fw-r1: S11 from build/x1600/rootfs, no logo1.jpeg or logo2.jpeg, logo-stock.jpeg is the stock logo ($(sudo -n wc -c < "$t/rn/etc/funeos/logo-stock.jpeg") bytes)"
    if [[ -d $dir/kgen ]]; then
        while IFS=$'\t' read -r set module vendor file src; do
            [[ $vendor != - ]] || continue
            want=$(sha256sum < "$u/rootfs/$vendor" | cut -c1-64)
            have=$(awk -v p="./module_driver/vendor/$(basename "$vendor")" '$2 == p {print $1}' "$t/r1.sha")
            [[ $have == "$want" ]] || die "module_driver/vendor/$(basename "$vendor") is not the stock $vendor"
        done < <(ksets_rows "$table" "$ksets")
        sudo -n cmp -s "$t/rn/etc/funeos-kernel" "$dir/kgen/etc/funeos-kernel" || die "/etc/funeos-kernel differs from the build"
        echo "fw-r1: sets ${ksets:-none}, open modules" \
            "$(ksets_rows "$table" "$ksets" | awk -F'\t' '$2 != "-" {print $2}' | paste -sd ' '), the stock ones in module_driver/vendor/"
    else
        want=$(sha256sum < "$u/rootfs/module_driver/soc_fb.ko" | cut -c1-64)
        have=$(awk '$2 == "./module_driver/soc_fb.ko" {print $1}' "$t/r1.sha")
        [[ $have == "$want" ]] || die "module_driver/soc_fb.ko is not the stock soc_fb.ko"
        echo "fw-r1: no sets, stock modules"
    fi
    echo "fw-r1: verify ok $out md5 $(md5sum < "$out" | cut -c1-32)"
}

cmd_info() {
    local img=${1:-} want=${2:-} m b bld bin seq ver sums n tag
    [[ -f $img ]] || die "info: no image ${img:-given}"
    [[ -f $u/iso/ota_config.in && -f $u/iso/ota_v0/ota_update.in ]] || die "info: no stock iso in $u/iso, run build/r1/fw.sh unpack"
    it=$(mktemp -d "${TMPDIR:-$work}/fwinfo.XXXXXX")
    trap 'sudo -n umount "$it/iso" 2> /dev/null; grep -qF " $it/iso " /proc/mounts || rm -rf "${it:?}"' EXIT
    mkdir "$it/iso"
    sudo -n mount -o loop,ro "$img" "$it/iso" || die "info: $img does not mount"
    files() { (cd "$1" && find . -type f | sed -E 's/\.[0-9a-f]{32}$//; s/\.[0-9]{4}$/.N/' | LC_ALL=C sort -u); }
    diff <(files "$u/iso") <(files "$it/iso") > /dev/null || die "info: $img iso file set differs from stock"
    cmp -s "$u/iso/ota_config.in" "$it/iso/ota_config.in" && cmp -s "$u/iso/ota_v0/ota_v0.ok" "$it/iso/ota_v0/ota_v0.ok" ||
        die "info: $img ota_config.in or ota_v0.ok differs from stock"
    mask() { sed -E '/^img_name=(rootfs|xImage)/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"; }
    diff <(mask "$u/iso/ota_v0/ota_update.in") <(mask "$it/iso/ota_v0/ota_update.in") > /dev/null ||
        die "info: $img ota_update.in differs from stock beyond the rootfs and kernel size and md5"
    walk "$it/iso/ota_v0" xImage "$it/xImage" >&2
    walk "$it/iso/ota_v0" rootfs.squashfs "$it/rootfs.squashfs" >&2
    m=$(md5sum < "$img" | cut -c1-32)
    sums=$(dirname "$img")/MD5SUMS
    if [[ -f $sums ]]; then
        n=$(basename "$img")
        [[ $(awk -v n="$n" '{f = $2; sub(/^\*/, "", f); sub(/^\.\//, "", f)} f == n {print $1}' "$sums") == "$m" ]] || die "info: $img md5 $m is not its MD5SUMS line"
    fi
    unsquashfs -q -d "$it/rn" "$it/rootfs.squashfs" etc/funeos/board etc/funeos/build etc/funeos/seq usr/bin/funeos > /dev/null ||
        die "info: $img rootfs does not unpack"
    b=$(cat "$it/rn/etc/funeos/board")
    bld=$(cat "$it/rn/etc/funeos/build")
    seq=$(cat "$it/rn/etc/funeos/seq")
    bin=$(md5sum < "$it/rn/usr/bin/funeos" | cut -c1-32)
    [[ $b == r1 ]] || die "info: $img is for board '$b', not r1"
    [[ $bld == "$bin" ]] || die "info: $img etc/funeos/build $bld is not the md5 $bin of usr/bin/funeos"
    ver=$(sed -n 's/^FUNEOS_VERSION //p' < <(strings -n 8 "$it/rn/usr/bin/funeos") | LC_ALL=C sort -u)
    [[ $ver != *$'\n'* ]] || die "info: $img usr/bin/funeos carries more than one version tag: ${ver//$'\n'/ }"
    if [[ -n $ver ]]; then
        tag=yes
        [[ -z $want || $ver == "$want" ]] || die "info: $img is version $ver, not $want"
    else
        tag=no
        if [[ -n $want ]]; then
            grep -qxF -- "$want" < <(strings -n 3 "$it/rn/usr/bin/funeos") || die "info: $img usr/bin/funeos does not carry the version $want"
            ver=$want
        fi
    fi
    echo "board $b"
    echo "build $bld"
    echo "seq $seq"
    echo "version ${ver:-unknown}"
    echo "tag $tag"
    echo "md5 $m"
    echo "size $(stat -c %s "$img")"
}

case ${1:-} in
    unpack) scratch_check; cmd_unpack ;;
    pack) scratch_check; unpack_check; cmd_pack ;;
    verify) scratch_check; unpack_check; cmd_verify ;;
    info) shift; cmd_info "$@" ;;
    all)
        scratch_check
        [[ -e $u ]] || cmd_unpack
        unpack_check
        cmd_pack
        cmd_verify
        "$repo/player/dev/mapkeep.sh" --class rest "${FUNEOS_PLAYER_OUT:-$repo/player/out}/r1/mips" || true
        ;;
    *) usage ;;
esac
