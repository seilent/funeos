#!/usr/bin/env bash
set -euo pipefail
umask 022

b=dx160
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/build/lib/image.sh"
dir=${FUNEOS_DX160_SCRATCH:-$work/dx160-fw}
out=$work/out/dx160
table=$repo/build/dx160/kernel.txt
parts=${FUNEOS_DX160_PARTS:-$work/dx160/parts}
vendor=${FUNEOS_DX160_VENDOR:-$work/dx160/vendor}
boot_max=$(conf boot_max)
. "$repo/build/dx160/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/dx160/fw.sh rootfs
       build/dx160/fw.sh pack
       build/dx160/fw.sh verify
       build/dx160/fw.sh all
       build/dx160/fw.sh imglist
       build/dx160/fw.sh data DIR
Kernel and second: cut from \$FUNEOS_DX160_PARTS/boot.img (default \$FUNEOS_WORK/dx160/parts, written by
build/dx160/install.sh parts), each checked against build/dx160/kernel.txt, and the second's patched rk-kernel.dtb
against its dtb row. Stock vendor files: from \$FUNEOS_DX160_VENDOR (default \$FUNEOS_WORK/dx160/vendor, the OTA's
vendor tree), each checked against its build/dx160/vendor.txt row and placed at its image path. Scratch:
\$FUNEOS_DX160_SCRATCH (default \$FUNEOS_WORK/dx160-fw). Output: \$FUNEOS_WORK/out/dx160/ (boot.img, system.img, md5.txt,
build.txt).
rootfs packs system.img, ext4 with no journal and its stamp block, for the backup partition. pack writes boot.img: the
stock header fields, the unit's kernel, its second with the Bluetooth host wake pin pulled down in rk-kernel.dtb (dtc
on the host) and its logos as cut, the early stage ramdisk, the Rockchip id. The boot logo is the resource partition's,
written by build/dx160/install.sh dev resource. data DIR writes DIR/data.img, the /data install state for the userdata
partition: .funeos-data and funeos/settings.ini with usbDebug=on.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

if [[ ${1:-} == data ]]; then
    (($# == 2)) || usage
    cmd_data "$2"
    exit 0
fi
image_main "$@"
