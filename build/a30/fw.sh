#!/usr/bin/env bash
set -euo pipefail
umask 022

[[ ${BOARD:-a30} == a30 ]] || { echo "fw-${BOARD}: build/a30/fw.sh builds the a30 image only" >&2; exit 2; }
b=a30
repo=$(cd "$(dirname "$0")/../.." && pwd)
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
dir=$work/a30-fw$sfx
out=$work/out/a30$sfx
upg=$work/out/a30$sfx.upg
km=${FUNEOS_A30_KERNEL_OUT:-$repo-a30-kernel-out}
kconfig=$km/stock/config
prev=${FUNEOS_A30_PREV:-}
first=${FUNEOS_A30_FIRST:-}
magic=FNA030U1
kern=zx300-2.02
tee=zx300-2.02
ups=(a50-1.02 zx300-2.02 a30-1.20)
sony=a30-1.20
boot_max=$(conf boot_max)
. "$here/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/a30/fw.sh unpack
       build/a30/fw.sh kmod
       build/a30/fw.sh rootfs
       build/a30/fw.sh pack
       build/a30/fw.sh upt
       build/a30/fw.sh verify
       build/a30/fw.sh all
       build/a30/fw.sh info [IMG]
       build/a30/fw.sh imglist
Stock: \$FUNEOS_WORK/sony-a30/ (the mirror's link to \$FUNEOS_STOCK_WORK/sony-a30/), Sony's public updates by the sha256
of build/a30/stock.txt; unpack writes \$FUNEOS_WORK/a30-sony/. kmod builds the Bluetooth and Wi-Fi modules from the
unpacked ZX300 2.02 parts into \$FUNEOS_A30_KERNEL_OUT (build/a30/kmod/build.sh), with Sony's modules beside them.
rootfs packs system.img: our own rootfs, ext4 with no journal over the android partition less its last 4096 bytes,
which hold the stamp funeos-system <UUID> <blocks>, with the stock files of build/a30/stockfiles.txt at their image
paths and the Wi-Fi modules beside the Wi-Fi helper in usr/libexec/funeos-wifi. pack writes
boot.img, the ZX300 2.02 boot with our early ramdisk, which mounts the stamped android partition read only and
switches to it, and tz.img. With FUNEOS_A30_DEVROOT=1 the ramdisk instead binds the tree at funeos-root on Sony's
system partition as the root, the rootfs carries the dev root mark etc/funeos/devroot, which starts adb at every boot
and which the release tools refuse, and the output goes beside the others with -devroot, with no .upg: upt refuses
the flag, all skips it, and info prints the build's build.txt and verified.txt. Output:
\$FUNEOS_WORK/out/a30/ and \$FUNEOS_WORK/out/a30.upg. \$FUNEOS_A30_PREV names the previous release's a30.upg, whose
heads the new heads extend; a build of a seq above 0 needs it, or \$FUNEOS_A30_FIRST set to its version for the first
release. all runs unpack, kmod, rootfs, pack, upt and verify. imglist prints the path of each file an image compare
reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

case ${1:-} in
    unpack) a30_unpack ;;
    kmod) a30_kmod ;;
    info)
        shift
        a30_info "$@"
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
