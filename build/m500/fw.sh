#!/usr/bin/env bash
set -euo pipefail
umask 022

b=m500
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/build/lib/image.sh"
dir=${FUNEOS_M500_SCRATCH:-$work/m500-fw}
out=$work/out/m500
table=$repo/build/m500/kernel.txt
ktable=$repo/build/m500/kernel/kernel.txt
fw=$(awk '$1 == "fw" {print $2; exit}' "$table")
kernel=${FUNEOS_M500_KERNEL:-$repo/$(awk '$1 == "dir" {print $2}' "$ktable")}
initboot=$dir/init/init_boot_m500rel.img
upt=$work/out/m500.upt
kconfig=$kernel/config
. "$repo/build/m500/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/m500/fw.sh rootfs
       build/m500/fw.sh inputs
       build/m500/fw.sh pack
       build/m500/fw.sh upt
       build/m500/fw.sh verify
       build/m500/fw.sh all
       build/m500/fw.sh imglist
       build/m500/fw.sh seq FILE
Firmware: the fw row of build/m500/kernel.txt names the one accepted HiBy firmware, whose vendor modules the kernel
loads. Kernel: \$FUNEOS_M500_KERNEL (default the dir in build/m500/kernel/kernel.txt), the stage
build/m500/kernel/build.sh writes: boot.img, Image, config, vmlinux.symvers and Module.symvers, each checked against
its row there, and its ktree against the recipe's ktree line. pack makes the init_boot image with
build/m500/init/mkrel.sh from the player output, the image's busybox and adbd, the HiBy modules in
\$FUNEOS_WORK/m500/1.10/modules, each checked against build/m500/init/mods.sha256, and the symbol sums of boot.img,
taken from vmlinux.symvers by build/m500/init/ksums.py.
Scratch: \$FUNEOS_M500_SCRATCH (default \$FUNEOS_WORK/m500-fw). Output: \$FUNEOS_WORK/out/m500/ (boot.img,
init_boot.img, system.img, rootfs.tgz, md5.txt, build.txt, verified.txt) and \$FUNEOS_WORK/out/m500.upt.
rootfs stages the root and packs it as system.img, ext4, for the image checks. pack copies the kernel's boot.img and
the init_boot image to init_boot.img, and writes rootfs.tgz, the staged root as a gzip tar: root relative names
in sorted order, owner 0:0, every time set to the build time, each mode its manifest row's (a dir whose row gives
the owner no read, the fsck jail's 111, is staged 755). upt writes m500.upt, container v2 (FNM500U1): boot.img
as boot, init_boot.img as initboot, rootfs.tgz as rootfs, and the image's etc/funeos/changes as its change block. A
seq 0 build of class release leaves it unsigned. A seq 0 test build of class testkey (FUNEOS_SIG_TESTKEY=1) signs it
with the test key into m500.upt.sig, checked with the host funeos-fwsig (BOARD=m500 player/build.sh host, needed by
every seq 0 build). build/sign/fw-sign.sh signs a tagged release (seq above 0). verify checks the root, boot.img and
init_boot.img against their inputs, rootfs.tgz against what rootfs staged, and m500.upt against all three.
seq FILE prints the seq an m500.upt carries, 0 included, which build/sign/fw-sign.sh holds to the tag's.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
inputs checks the files rootfs reads, with no image.
EOF
    exit 2
}

if [[ ${1:-} == seq ]]; then
    (($# == 2)) || usage
    python3 -I "$repo/build/m500/upt.py" seq "$2"
    exit 0
fi
image_main "$@"
