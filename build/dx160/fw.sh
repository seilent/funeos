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
ota=${FUNEOS_DX160_OTA:-$work/dx160-stock/img}
prev=${FUNEOS_DX160_PREV:-}
first=${FUNEOS_DX160_FIRST:-}
upt=$work/out/dx160.upt
boot_max=$(conf boot_max)
. "$repo/build/dx160/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/dx160/fw.sh rootfs
       build/dx160/fw.sh pack
       build/dx160/fw.sh upt
       build/dx160/fw.sh verify
       build/dx160/fw.sh all
       build/dx160/fw.sh imglist
       build/dx160/fw.sh data DIR
       build/dx160/fw.sh rows FW BOOT
       build/dx160/fw.sh seq FILE
Firmware: each fw row set of build/dx160/kernel.txt is one accepted iBasso firmware. Its stock boot is
\$FUNEOS_DX160_PARTS/boot.img (from parts: default \$FUNEOS_WORK/dx160/parts, the dev unit's cut, written by
build/dx160/install.sh parts) or \$FUNEOS_DX160_OTA/boot.img (from ota: default \$FUNEOS_WORK/dx160-stock/img, the OTA's
boot), checked against its boot row; its kernel and second are cut from it and checked against their rows, and the
second's patched rk-kernel.dtb against its dtb row. Stock vendor files: from \$FUNEOS_DX160_VENDOR (default
\$FUNEOS_WORK/dx160/vendor, the OTA's vendor tree), each checked against its build/dx160/vendor.txt row and placed at its
image path. Scratch: \$FUNEOS_DX160_SCRATCH (default \$FUNEOS_WORK/dx160-fw). Output: \$FUNEOS_WORK/out/dx160/ (boot.img,
boot-FW.img, system.img, md5.txt, build.txt) and \$FUNEOS_WORK/out/dx160.upt.
rootfs packs system.img, ext4 with no journal and its stamp block, for the backup partition. pack writes boot-FW.img
for each firmware: its stock boot's header but ramdisk_size and the Rockchip id, its kernel, its second with the
Bluetooth host wake pin pulled down in rk-kernel.dtb (dtc on the host) and the fune logo in logo.bmp and
logo_kernel.bmp (build/dx160/rsce.py logo), the early stage ramdisk; boot.img is the boot-FW.img of the firmware from
parts. The dev unit's boot logo is the resource partition's, written by build/dx160/install.sh dev resource. upt
writes dx160.upt, container v2 (FND160U1): heads, the boot-FW.img of every firmware as boots, system.img as system,
the fune logo as logo (the BMP of kernel.txt's logo row, build/dx160/logo.bmp.gz gunzipped), the image's
etc/funeos/changes as its change block. A seq 0 build of class release leaves it unsigned; a seq 0 test
build of class testkey (FUNEOS_SIG_TESTKEY=1) signs it with the test key into dx160.upt.sig, checked with the host
funeos-fwsig (BOARD=dx160 player/build.sh host, needed by every seq 0 build); a tagged release (seq above 0) is signed
by build/sign/fw-sign.sh. Its ibasso rows are build/dx160/installer.txt's, one per
firmware in kernel.txt order, each the stock boot over its header lengths. \$FUNEOS_DX160_PREV names the previous
release's dx160.upt, whose ibasso and funeos rows the new heads extend; a build of a seq above 0 needs it, or
\$FUNEOS_DX160_FIRST set to its version for the first release. data DIR writes DIR/data.img, the /data install state for
the userdata partition: .funeos-data and funeos/settings.ini with usbDebug=on. rows FW BOOT prints the kernel.txt rows
and the installer.txt ibasso row of a stock boot image of firmware FW. seq FILE prints the seq a dx160.upt carries, 0
included, which build/sign/fw-sign.sh holds to the tag's.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

if [[ ${1:-} == data ]]; then
    (($# == 2)) || usage
    cmd_data "$2"
    exit 0
fi
if [[ ${1:-} == rows ]]; then
    (($# == 3)) || usage
    cmd_rows "$2" "$3"
    exit 0
fi
if [[ ${1:-} == seq ]]; then
    (($# == 2)) || usage
    python3 -I "$repo/build/dx160/upt.py" seq "$2"
    exit 0
fi
image_main "$@"
