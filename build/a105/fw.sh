#!/usr/bin/env bash
set -euo pipefail
umask 022

b=a105
repo=$(cd "$(dirname "$0")/../.." && pwd)
bringup=${FUNEOS_A105_BRINGUP:-0}
[[ $bringup == 0 || $bringup == 1 ]] || { echo "fw-a105: FUNEOS_A105_BRINGUP $bringup, want 0 or 1" >&2; exit 2; }
. "$repo/build/lib/image.sh"
sfx=
[[ $bringup == 1 ]] && sfx=-bringup
dir=${FUNEOS_A105_SCRATCH:-$work/a105-fw$sfx}
out=$work/out/a105$sfx
table=$repo/build/a105/kernel/kernel.txt
kernel=${FUNEOS_A105_KERNEL:-$repo/$(awk '$1 == "dir" {print $2}' "$table")}
stock=${FUNEOS_A105_STOCK:-$repo/work/nw-a105/ota/img000}
bootb_src=${FUNEOS_A105_BOOTB:-$repo/work/nw-a105/root/ap/apatch-boot-r2.img}
bootb_md5s=$(awk '$2 == "bootb" {printf "%s ", $3}' "$repo/build/a105/stock.txt")
outb=$out/slot-b
boot_max=$(conf boot_max)
dtbo_max=$(conf dtbo_max)
vbmeta_max=$(conf vbmeta_max)
bootbase=$(conf boot_base)
cmdline="$(conf cmdline_stock) $(conf cmdline_add)"
vfw=$repo/$(conf vendor)
dt004=$repo/$(conf dtbo_prop)
release=$(awk '$1 == "release" {print $2}' "$table")
upt=$work/out/a105$sfx.upt
. "$repo/build/a105/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/a105/fw.sh rootfs
       build/a105/fw.sh inputs
       build/a105/fw.sh pack
       build/a105/fw.sh upt
       build/a105/fw.sh verify
       build/a105/fw.sh all
       build/a105/fw.sh imglist
Kernel: \$FUNEOS_A105_KERNEL (default the dir in build/a105/kernel/kernel.txt), every file checked against that
table, its config with CONFIG_EXFAT_FS=y. Scratch: \$FUNEOS_A105_SCRATCH (default \$FUNEOS_WORK/a105-fw). Output:
\$FUNEOS_WORK/out/a105/.
\$FUNEOS_A105_BRINGUP=1 adds /etc/funeos/norefill (no A/B refill on any path) and builds into a105-fw-bringup and
out/a105-bringup. Stock 4.06
images for the verify comparisons: \$FUNEOS_A105_STOCK (default work/nw-a105/ota/img000). slot-b/boot_b.img is
the unit's slot b boot image with the recovery ramdisk in place of its own, kept out of md5.txt (its own
slot-b/md5.txt): \$FUNEOS_A105_BOOTB (default work/nw-a105/root/ap/apatch-boot-r2.img, the APatch r2 image; any
image of a bootb row in build/a105/stock.txt). upt writes \$FUNEOS_WORK/out/a105.upt (a105-bringup.upt
for a bring up build), container v2, from the packed system, dtbo, dtbo-004, vbmeta and boot images; a seq 0 build
of class testkey or fwtest signs it with the test key into a105.upt.sig, a seq 0 build of class release leaves it
unsigned, a tagged release (seq above 0) is signed by fw-sign.sh. pack also writes dtbo-004.img
for icx1293_004: the six DTBs with the u32 property of build/a105/dtbo-004.txt (node path, name, value) added by
fdtput.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
inputs checks the files rootfs reads, with no image.
EOF
    exit 2
}

image_main "$@"
