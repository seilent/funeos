#!/usr/bin/env bash
set -euo pipefail
umask 022

b=m500
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/build/lib/image.sh"
dir=${FUNEOS_M500_SCRATCH:-$work/m500-fw}
out=$work/out/m500
table=$repo/build/m500/kernel.txt
bootimg=boot_b.img
fw=$(awk '$1 == "fw" {print $2; exit}' "$table")
stock=${FUNEOS_M500_STOCK:-$work/m500/$fw}
initboot=${FUNEOS_M500_INITBOOT:-}
upt=$work/out/m500.upt
kconfig=$dir/fw/$fw/config
. "$repo/build/m500/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/m500/fw.sh rootfs
       build/m500/fw.sh pack
       build/m500/fw.sh upt
       build/m500/fw.sh verify
       build/m500/fw.sh all
       build/m500/fw.sh imglist
       build/m500/fw.sh seq FILE
Firmware: the fw row of build/m500/kernel.txt names the one accepted HiBy firmware. The stock dir is
\$FUNEOS_M500_STOCK (default \$FUNEOS_WORK/m500/FW): boot_b.img, the unit's slot B boot partition, with
boot_b.img.sha256 beside it, checked against its boot row. The kernel and its config are cut from it, and the kernel
is checked against the release row. The init_boot image is \$FUNEOS_M500_INITBOOT, the file
build/m500/init/mkrel.sh writes, with no default. Before their first step rootfs, pack, upt, verify and all check the
stock boot against boot_b.img.sha256 and stop on a missing sum or a mismatch.
Scratch: \$FUNEOS_M500_SCRATCH (default \$FUNEOS_WORK/m500-fw). Output: \$FUNEOS_WORK/out/m500/ (boot.img,
init_boot.img, system.img, rootfs.tgz, md5.txt, build.txt, verified.txt) and \$FUNEOS_WORK/out/m500.upt.
rootfs stages the root and packs it as system.img, ext4, for the image checks. pack copies the stock boot to boot.img
and the init_boot image to init_boot.img, and writes rootfs.tgz, the staged root as a gzip tar: root relative names
in sorted order, owner 0:0, every time set to the build time, each mode its manifest row's (a dir whose row gives
the owner no read, the fsck jail's 111, is staged 755). upt writes m500.upt, container v2 (FNM500U1): boot.img
as boot, init_boot.img as initboot, rootfs.tgz as rootfs, and the image's etc/funeos/changes as its change block. A
seq 0 build of class release leaves it unsigned. A seq 0 test build of class testkey (FUNEOS_SIG_TESTKEY=1) signs it
with the test key into m500.upt.sig, checked with the host funeos-fwsig (BOARD=m500 player/build.sh host, needed by
every seq 0 build). build/sign/fw-sign.sh signs a tagged release (seq above 0). verify checks the root, boot.img and
init_boot.img against their inputs, rootfs.tgz against what rootfs staged, and m500.upt against all three.
seq FILE prints the seq an m500.upt carries, 0 included, which build/sign/fw-sign.sh holds to the tag's.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

if [[ ${1:-} == seq ]]; then
    (($# == 2)) || usage
    python3 -I "$repo/build/m500/upt.py" seq "$2"
    exit 0
fi
case ${1:-} in
    rootfs | pack | upt | verify | all) hook_kernel stock ;;
esac
image_main "$@"
