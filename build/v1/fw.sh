#!/usr/bin/env bash
set -euo pipefail

b=v1
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/build/lib/image.sh"
stock_given=${FUNEOS_V1_STOCK:-}
stock=${FUNEOS_V1_STOCK:-$work/tempotec-v1/v1.upt}
dir=$work/v1
u=$dir
out=$work/out/v1.upt
kernel=${FUNEOS_V1_KERNEL:-${FUNEOS_KERNEL_OUT:-$repo-kernel-out}}
[[ ! -d $kernel ]] || kernel=$(cd "$kernel" && pwd)
codec=${FUNEOS_V1_CODEC-}
ksets=${FUNEOS_V1_SETS-$(conf ksets | awk '$1 == "kernel" {print $2}')}
ksets=$(echo $ksets | tr ' ' ',' | tr -s ,)
ksets=${ksets#,}
ksets=${ksets%,}
. "$repo/build/v1/hooks.sh"

usage() {
    cat >&2 <<EOF
usage: build/v1/fw.sh unpack
       build/v1/fw.sh pack
       build/v1/fw.sh verify
       build/v1/fw.sh all
       build/v1/fw.sh info IMG [DESCRIBE]
       build/v1/fw.sh imglist
Stock image: \$FUNEOS_V1_STOCK (default work/tempotec-v1/v1.upt). Output: work/out/v1.upt.
Kernel: \$FUNEOS_V1_KERNEL, a kernel/build.sh output dir (default the kernel/build.sh default output), with the
\$FUNEOS_V1_SETS of kernel/modules.tsv (default $(conf ksets | awk '$1 == "kernel" {print $2}'), empty for the kernel set
only). \$FUNEOS_V1_CODEC=dev packs the dev codec module, out:modules/dev/codec_cs43198_dual.ko.
imglist prints the path of each file the gate's image compare reads, relative to \$FUNEOS_WORK. info prints the
md5 of the image's usr/bin/funeos-fwsig as fwsig (none without one) and copies it to \$FUNEOS_INFO_FWSIG when set.
EOF
    exit 2
}

image_main "$@"
