#!/usr/bin/env bash
set -euo pipefail
umask 022
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
tag=android13-5.15-2024-09_r1
head=a5cbf9472ba5c796e88486c060fdf407e464276c
sha=c066b029b63e3d9c83abf84fac0c1b074b1fbdd463cdd02c36a6eed82e85eb3c
size=1158225920
stamp="Tue Sep 17 13:46:25 2024 +0000"
epoch=1726580785
cl_head=9f759dee5cdc5f85d076c642a192f6a9232f7058
cl_tree=0fa3cd27f61cc798aa9553b856ec89b36316efb6
cl_dir=clang-r450784e
tc=${FUNEOS_M500_CLANG:-}
mods=${FUNEOS_M500_KMODS:-}
staged=(boot.img Image config vmlinux.symvers Module.symvers)

die() {
    echo "m500 kernel build.sh: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: build.sh WORK TARBALL [KERNEL_TXT]
       build.sh tree WORK TARBALL
       build.sh check WORK [KERNEL_TXT]
       build.sh hash
WORK is a fresh dir. TARBALL is the git archive tar of kernel/common tag $tag (commit
$head, $size bytes, sha256 $sha).
tree extracts it into WORK/tree, applies patches/series and puts modsig.pem in as certs/funeos-m500.pem.
The full build then configures gki_defconfig with the tag's GKI symbol lists plus power_supply_class as the trim list,
module signing off and modsig.pem as the module certificate, builds Image and the modules in WORK/out, checks that
every listed symbol is exported, runs kmi.sh against HiBy's vendor modules, packs boot.img (header v4, os 13.0.0,
patch level 2024-12, no ramdisk, no command line, as HiBy's boot_b.img), stages ${staged[*]} in
WORK/stage and runs check.
check holds each file in WORK/stage to its sha256 row of KERNEL_TXT (default kernel.txt beside this script), writes
hash to WORK/stage/ktree and, in the repo, holds it to the ktree line of build/m500/image.conf.
hash prints the sha256 of the files here but kernel.txt.
Toolchain: \$FUNEOS_M500_CLANG, a checkout of platform/prebuilts/clang/host/linux-x86 at $cl_head
whose $cl_dir files hash to tree $cl_tree.
KMI: \$FUNEOS_M500_KMODS, a dir holding HiBy's vendor modules (the vendor_dlkm and vendor_boot sets).
Jobs: \$FUNEOS_M500_JOBS, default 4.
EOF
    exit 2
}

tree_hash() {
    (
        cd "$here"
        find . -type f ! -path ./kernel.txt -print0 | sort -z | xargs -0 sha256sum
    ) | sha256sum | cut -c1-64
}

check() {
    local st=$1 table=$2 f want got bad=0 rec m
    [[ -f $table ]] || die "no kernel table $table"
    for f in "${staged[@]}"; do
        [[ -f $st/$f ]] || die "no $st/$f"
        got=$(sha256sum < "$st/$f" | cut -c1-64)
        want=$(awk -v f="$f" '$1 == f {print $2}' "$table")
        if [[ $got == "$want" ]]; then
            echo "ok   $f $got"
        else
            echo "FAIL $f $got, want ${want:-no row}"
            bad=1
        fi
    done
    ((bad == 0)) || die "$st does not match $table"
    echo "$st matches $table"
    got=$(tree_hash)
    echo "$got" > "$st/ktree"
    echo "$st/ktree $got"
    rec=$here/../image.conf
    [[ -f $rec ]] || return 0
    m=$(awk '$1 == "ktree" {print $2}' "$rec")
    [[ $got == "$m" ]] || die "$here hashes to $got, the ktree line of $rec is ${m:-missing}"
    echo "$here matches the ktree line of $rec"
}

case ${1:-} in
    hash)
        (($# == 1)) || usage
        tree_hash
        exit 0
        ;;
    check)
        (($# == 2 || $# == 3)) || usage
        check "$2/stage" "${3:-$here/kernel.txt}"
        exit 0
        ;;
esac

mode=all
if [[ ${1:-} == tree ]]; then
    mode=tree
    shift
fi
[[ $# == 2 || ($# == 3 && $mode == all) ]] || usage
w=$1
tarball=$2
table=${3:-$here/kernel.txt}
[[ ! -e $w ]] || die "$w exists, give a fresh work dir"
[[ -f $tarball ]] || die "no tarball $tarball"
[[ $mode == tree || -f $table ]] || die "no kernel table $table"
[[ $(stat -L -c %s "$tarball") == "$size" ]] || die "$tarball is not $size bytes"
echo "$sha  $tarball" | sha256sum -c --status || die "sha256 mismatch for $tarball"
[[ $(git get-tar-commit-id < "$tarball") == "$head" ]] || die "$tarball is not the git archive of $head"
if [[ $mode == all ]]; then
    [[ -n $tc && -d $tc ]] || die "FUNEOS_M500_CLANG is not a dir: the clang checkout at $cl_head"
    [[ -n $mods && -d $mods ]] || die "FUNEOS_M500_KMODS is not a dir: HiBy's vendor modules for the KMI check"
    tc=$(cd "$tc" && pwd)
    [[ $(git -C "$tc" rev-parse HEAD) == "$cl_head" ]] || die "$tc is not at $cl_head"
    x=$(mktemp -d)
    GIT_INDEX_FILE=$x/index git -C "$tc" add -f -A -- "$cl_dir" || die "$tc/$cl_dir not hashed"
    t=$(GIT_INDEX_FILE=$x/index git -C "$tc" write-tree --prefix="$cl_dir/") || die "$tc/$cl_dir not hashed"
    rm -rf "${x:?}"
    [[ $t == "$cl_tree" ]] || die "$tc/$cl_dir hashes to tree $t, want $cl_tree"
    v=$("$tc/$cl_dir/bin/clang" --version | sed -n 1p)
    [[ $v == *"based on r450784e"* ]] || die "$tc/$cl_dir/bin/clang is not r450784e: $v"
    rev=$(awk '$1 == "rev" {print $2}' "$table")
    release=$(awk '$1 == "release" {print $2}' "$table")
    [[ -n $rev && -n $release ]] || die "$table has no rev or release row"
fi

names=$(grep -v -e '^#' -e '^$' "$here/patches/series" | sort)
[[ $names == "$(find "$here/patches" -name '*.patch' -printf '%f\n' | sort)" ]] ||
    die "patches/series and the patch files in patches/ differ"

mkdir -p "$w/tree"
w=$(cd "$w" && pwd)
src=$w/tree
tar -x -f "$tarball" -C "$src"
n=0
while read -r p; do
    [[ -z $p || $p == '#'* ]] && continue
    patch -p1 -F0 -N -s --batch --no-backup-if-mismatch -r - -d "$src" -i "$here/patches/$p" ||
        die "$p does not apply"
    n=$((n + 1))
done < "$here/patches/series"
install -m 644 "$here/modsig.pem" "$src/certs/funeos-m500.pem"
echo "applied $n patches: $src"
[[ $mode == all ]] || exit 0

jobs=${FUNEOS_M500_JOBS:-4}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || die "FUNEOS_M500_JOBS is not a count: $jobs"
unset MAKEFLAGS
o=$w/out
export PATH=$tc/$cl_dir/bin:$PATH KBUILD_BUILD_USER=build-user KBUILD_BUILD_HOST=build-host KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP=$stamp SOURCE_DATE_EPOCH=$epoch
k=(make -C "$src" O="$o" ARCH=arm64 LLVM=1 LLVM_IAS=1 CC=clang HOSTCC=clang HOSTCXX=clang++
    KCFLAGS=-D__ANDROID_COMMON_KERNEL__ BRANCH=android13-5.15 KMI_GENERATION=8 LOCALVERSION=-android13-8-g${head:0:12})
mkdir -p "$o"
"${k[@]}" gki_defconfig > "$w/config.log" 2>&1 || die "gki_defconfig, $w/config.log"
g=$src/build.config.gki.aarch64
lists=$(sed -n 's|^KMI_SYMBOL_LIST=||p' "$g"; sed -n '/^ADDITIONAL_KMI_SYMBOL_LISTS="/,/^"/p' "$g" | grep '^android/')
n=0
for f in $lists; do
    [[ -f $src/$f ]] || die "symbol list $f is not in the tree"
    n=$((n + 1))
done
for f in $lists; do
    cat "$src/$f"
done | sed -e 's/#.*//' -e '/^\[/d' -e 's/[[:space:]]//g' -e '/^$/d' | sort -u > "$w/kmi-lists.txt"
! grep -qx power_supply_class "$w/kmi-lists.txt" || die "power_supply_class is already listed"
l=$src/abi_symbollist.raw
{ cat "$w/kmi-lists.txt"; echo power_supply_class; } | sort -u > "$l"
echo "symbol lists $n, $(wc -l < "$w/kmi-lists.txt") symbols, $(wc -l < "$l") with power_supply_class"
"$src/scripts/config" --file "$o/.config" -d UNUSED_SYMBOLS -e TRIM_UNUSED_KSYMS \
    --set-str UNUSED_KSYMS_WHITELIST abi_symbollist.raw -d MODULE_SIG_ALL --set-str MODULE_SIG_KEY certs/funeos-m500.pem
"${k[@]}" olddefconfig >> "$w/config.log" 2>&1 || die "olddefconfig, $w/config.log"
for c in CONFIG_TRIM_UNUSED_KSYMS=y 'CONFIG_UNUSED_KSYMS_WHITELIST="abi_symbollist.raw"' CONFIG_LTO_CLANG_FULL=y \
    CONFIG_CFI_CLANG=y CONFIG_MODVERSIONS=y CONFIG_MODULE_SIG=y CONFIG_MODULE_SIG_PROTECT=y \
    '# CONFIG_MODULE_SIG_ALL is not set' 'CONFIG_MODULE_SIG_KEY="certs/funeos-m500.pem"' CONFIG_DEBUG_INFO_BTF=y \
    CONFIG_PREEMPT=y CONFIG_BT_HCIUART_QCA=y CONFIG_POWER_SUPPLY=y CONFIG_EXFAT_FS=y CONFIG_IKCONFIG=y; do
    grep -qxF "$c" "$o/.config" || die ".config lacks $c"
done
echo "building with $jobs jobs: Image modules"
"${k[@]}" -j"$jobs" Image modules > "$w/build.log" 2>&1 || { tail -n 30 "$w/build.log" >&2; die "make failed, $w/build.log"; }
[[ $(cat "$o/include/config/kernel.release") == "$release" ]] || die "kernel.release is not $release"
cut -f2 "$o/Module.symvers" | sort -u > "$w/exported.txt"
comm -23 "$l" "$w/exported.txt" > "$w/not-exported.txt"
[[ ! -s $w/not-exported.txt ]] || die "$(wc -l < "$w/not-exported.txt") listed symbols are not exported, $w/not-exported.txt"
grep -qP '\tpower_supply_class\t' "$o/vmlinux.symvers" || die "power_supply_class is not in vmlinux.symvers"
"$here/kmi.sh" "$o/Module.symvers" "$mods" "$w/kmi"
st=$w/stage
mkdir -p "$st"
mkbootimg --header_version 4 --kernel "$o/arch/arm64/boot/Image" --os_version 13.0.0 --os_patch_level 2024-12 \
    -o "$st/boot.img" || die "mkbootimg failed"
(($(stat -c %s "$st/boot.img") <= 100663296)) || die "boot.img is larger than boot_b, 100663296 bytes"
cp "$o/arch/arm64/boot/Image" "$o/vmlinux.symvers" "$o/Module.symvers" "$st/"
cp "$o/.config" "$st/config"
grep -qaF "Linux version $release (" "$st/Image" || die "$st/Image is not release $release"
echo "rev $rev, release $release"
check "$st" "$table"
