#!/usr/bin/env bash
set -euo pipefail
umask 022

b=${BOARD:-a30}
[[ $b == a30 || $b == a40 || $b == a50 ]] || { echo "fw-$b: build/a30/fw.sh builds the a30, a40 and a50 images only" >&2; exit 2; }
repo=$(cd "$(dirname "$0")/../.." && pwd)
recipe=$repo/build/a30/image.conf
. "$repo/build/lib/image.sh"
[[ -d $work ]] || die "no work dir $work"
[[ ! -L $(realpath -s -m "$work") && $(realpath -e "$work") == "$(realpath -s -m "$work")" ]] ||
    die "$work is or sits under a link, give FUNEOS_WORK a dir of its own"
here=$repo/build/a30
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
devroot=${FUNEOS_A30_DEVROOT:-0}
[[ $devroot == 0 || $devroot == 1 ]] || die "FUNEOS_A30_DEVROOT $devroot, want 0 or 1"
sfx=
[[ $devroot == 0 ]] || sfx=-devroot
stock=$work/sony-a30
u=$work/a30-sony
dir=$work/$b-fw$sfx
out=$work/out/$b$sfx
upg=$work/out/$b$sfx.upg
case $b in
    a30)
        km=${FUNEOS_A30_KERNEL_OUT:-$repo-a30-kernel-out}
        kpins=$here/kmod/stock.txt
        magic=FNA030U1 kern=zx300-2.02 tee=zx300-2.02 sony=a30-1.20
        ups=(a50-1.02 zx300-2.02 a30-1.20)
        ;;
    a40)
        km=${FUNEOS_A40_KERNEL_OUT:-$repo-a40-kernel-out}
        kpins=$here/kmod/stock-a40.txt
        magic=FNA040U1 kern=a40-1.10 tee=a40-1.10 sony=a40-1.10
        ups=(a50-1.02 a40-1.10)
        ;;
    a50)
        km=${FUNEOS_A50_KERNEL_OUT:-$repo-a50-kernel-out}
        kpins=$here/kmod/stock-a50.txt
        magic=FNA050U1 kern=a50-1.02 tee=a50-1.02 sony=a50-1.02
        ups=(a50-1.02)
        ;;
esac
kconfig=$km/stock/config
prev=${FUNEOS_A30_PREV:-}
first=${FUNEOS_A30_FIRST:-}
packed=${FUNEOS_A30_PACKED:-0}
[[ $packed == 0 || $packed == 1 ]] || die "FUNEOS_A30_PACKED $packed, want 0 or 1"
boot_max=$(conf boot_max)
. "$here/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/a30/fw.sh unpack
       build/a30/fw.sh kmod
       build/a30/fw.sh inputs
       build/a30/fw.sh writer
       build/a30/fw.sh rootfs
       build/a30/fw.sh pack
       build/a30/fw.sh upt
       build/a30/fw.sh verify
       build/a30/fw.sh all
       build/a30/fw.sh info [IMG]
       build/a30/fw.sh imglist
       build/a30/fw.sh seq UPG
BOARD a30 (default), a40 or a50. Stock: \$FUNEOS_WORK/sony-a30/ (the mirror's link to \$FUNEOS_STOCK_WORK/sony-a30/), Sony's
public updates by the sha256 of build/a30/stock.txt, and keys.txt with the values of Sony's programs that open them
(build/a30/sonyupg.py: one line each of wrap <16 characters>, iv <16 characters> and kas <a30|a40|a50|zx300> <64 hex
digits>, a player's kas is in its NVP); unpack writes \$FUNEOS_WORK/a30-sony/. kmod builds the Bluetooth,
Wi-Fi, exFAT, card detect, USB network and system call modules from the unpacked parts of the board's kernel (ZX300 2.02 for the a30, A40 1.10 for the a40, A50
1.02 for the a50) into \$FUNEOS_A30_KERNEL_OUT, \$FUNEOS_A40_KERNEL_OUT or \$FUNEOS_A50_KERNEL_OUT (build/a30/kmod/build.sh, pinned by
build/a30/kmod/stock.txt, stock-a40.txt or stock-a50.txt), with Sony's modules beside them. rootfs packs system.img: our own rootfs,
ext4 with no journal, its files plus a fifth, and behind it 4096 bytes that hold the stamp funeos-system <UUID>
<blocks>, with the board's stock files of build/a30/stockfiles.txt at their image paths, the Wi-Fi modules beside the
Wi-Fi helper in usr/libexec/funeos-wifi, the Bluetooth modules once the board's kBtCleared is 1, exfat.ko, funeos-card.ko, funeos-uac.ko, funeos-ncm.ko and funeos-swi.ko in lib/modules, and the
writer: usr/libexec/funeos-writer/recovery.img, the board's Sony boot with a ramdisk that runs funeos-writer and powers
off, its sha256 in etc/funeos/writer. pack writes boot.img, the board's Sony boot with our early ramdisk, which mounts
the stamped android partition read only and switches to it, and tz.img. With FUNEOS_A30_DEVROOT=1 the ramdisk instead binds the tree at funeos-root on Sony's
system partition as the root, the rootfs carries the dev root mark etc/funeos/devroot, which starts adb at every boot
and which the release tools refuse, and the output goes beside the others with -devroot, with no .upg: upt refuses
the flag, all skips it, and info prints the build's build.txt and verified.txt. Output: \$FUNEOS_WORK/out/<board>/
and \$FUNEOS_WORK/out/<board>.upg. \$FUNEOS_A30_PREV names the previous release's <board>.upg, whose heads the new
heads extend; a build of a seq above 0 needs it, or \$FUNEOS_A30_FIRST set to its version for the first release.
With FUNEOS_A30_PACKED=1 the .upg holds system.img packed, which v0.6.2.2 and older refuse: release-build.sh and site-publish.sh take none. all
runs unpack, kmod, rootfs, pack, upt and verify. imglist prints the path of each file an image compare reads,
relative to \$FUNEOS_WORK. inputs runs unpack and kmod and checks the files rootfs reads, with no image. writer
builds recovery.img alone and puts it into the built player, for a player package or a dev player, never for an
image; player/build.sh takes it out again. seq UPG prints
the seq an a30.upg, a40.upg or a50.upg carries, 0 included, which build/sign/fw-sign.sh holds to the tag's.
EOF
    exit 2
}

case ${1:-} in
    unpack) a30_unpack ;;
    kmod) a30_kmod ;;
    inputs)
        a30_unpack
        a30_kmod
        image_main inputs
        ;;
    writer)
        a30_unpacked
        stage_inputs
        hook_kernel writer
        hook_kernel writer_check
        python3 "$repo/player/tools/addwriter.py" put "$o/$arch/funeos" "$dir/recovery.img" ||
            die "the writer did not go into $o/$arch/funeos"
        ;;
    info)
        shift
        a30_info "$@"
        ;;
    seq)
        (($# == 2)) || usage
        python3 -I "$here/upg.py" info "$2" | sed -n 's/^seq //p'
        ;;
    upt)
        [[ $devroot == 0 ]] || die "FUNEOS_A30_DEVROOT=1 builds no ${upg##*/}: its system.img would replace the system partition the dev root binds"
        image_main upt
        ;;
    all)
        a30_unpack
        a30_kmod
        image_main all
        ;;
    *) image_main "$@" ;;
esac
