#!/usr/bin/env bash
set -euo pipefail

b=r1
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/build/lib/image.sh"
. "$repo/build/x1600/ksets.sh"
stock_given=${FUNEOS_R1_STOCK:-}
stock=${FUNEOS_R1_STOCK:-$repo/work/r1/stock-v1.6-r1.upt}
u=${FUNEOS_R1_UNPACK:-$repo/work/hiby-r1}
dir=${FUNEOS_R1_SCRATCH:-$work/r1-fw}
out=$work/out/r1.upt
kept=("$repo/work/r1" "$repo/work/hiby-r1" "$u")
kernel=${FUNEOS_R1_KERNEL:-${FUNEOS_KERNEL_OUT:-$repo-kernel-out}}
[[ ! -d $kernel ]] || kernel=$(cd "$kernel" && pwd)
ximg=${FUNEOS_R1_XIMAGE-kernel}
codec=${FUNEOS_R1_CODEC-}
if [[ $ximg == stock ]]; then
    ksets=$(ksets_norm "${FUNEOS_R1_SETS-$(conf ksets | awk '$1 == "stock" {print $2}')}")
else
    ksets=$(ksets_norm "${FUNEOS_R1_SETS-$(conf ksets | awk '$1 == "kernel" {print $2}')}")
fi
. "$repo/build/r1/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/r1/fw.sh unpack
       build/r1/fw.sh pack
       build/r1/fw.sh verify
       build/r1/fw.sh all
       build/r1/fw.sh info IMG [DESCRIBE]
       build/r1/fw.sh imglist
Stock image: \$FUNEOS_R1_STOCK (default work/r1/stock-v1.6-r1.upt), unpacked once to \$FUNEOS_R1_UNPACK
(default work/hiby-r1). Scratch: \$FUNEOS_R1_SCRATCH (default \$FUNEOS_WORK/r1-fw). Output: \$FUNEOS_WORK/out/r1.upt.
Kernel: \$FUNEOS_R1_XIMAGE kernel (default) takes the xImage of \$FUNEOS_R1_KERNEL (default the kernel/build.sh default
output), stock keeps the stock xImage. \$FUNEOS_R1_SETS (default $(conf ksets | awk '$1 == "kernel" {print $2}'), with the stock xImage $(conf ksets | awk '$1 == "stock" {print $2}'))
installs the sets of kernel/boards/r1/modules.tsv from \$FUNEOS_R1_KERNEL, each replaced stock module kept in
module_driver/vendor/; the stock xImage takes kernel,fb or nothing, empty keeps the stock modules.
imglist prints the path of each file the gate's image compare reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

image_main "$@"
