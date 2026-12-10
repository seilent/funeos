#!/usr/bin/env bash
set -euo pipefail
umask 022

here=$(cd "$(dirname "$0")" && pwd)
tc=${FUNEOS_A105_TC:-}
sha=cd8942393d154c3ff72dd0c85cd32b7b0a3c60e20afd89e7b40a7d2454319d3f
proj=/mnt/slave/workspace/izumo-android-common/projects
ksrc=vendor/nxp-opensource/kernel_imx
kobj=out/target/product/icx1293/obj/KERNEL_OBJ
host=eff0b452e452
dtb=sony-imx8mm-icx1293

die() {
    echo "a105 kernel build.sh: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: build.sh WORK TARBALL [KERNEL_TXT]
       build.sh tree WORK TARBALL
       build.sh hash
WORK is a fresh dir. TARBALL is Sony's 2021 gpl_source.tgz (sha256 $sha).
tree extracts kernel_imx into WORK/tree/$ksrc and applies patches/series.
The full build then builds in WORK/tree/$kobj, stages into WORK/stage in the
kernel.txt layout, checks every row of KERNEL_TXT (default kernel.txt beside
this script, else the repo's kernel/boards/a105/kernel.txt), writes hash to
WORK/stage/ktree, and in the repo checks the ktree line of
build/a105/image.conf against hash. hash prints the sha256 of the files here
but kernel.txt.
Toolchain: \$FUNEOS_A105_TC, required by the full build.
EOF
    exit 2
}

tree_hash() {
    (
        cd "$here"
        find . -type f ! -path ./kernel.txt ! -name '*.pyc' ! -path '*/__pycache__/*' -print0 | LC_ALL=C sort -z |
            xargs -0 sha256sum
    ) | sha256sum | cut -c1-64
}

ns() {
    local w=$1 rev=$2 cfg=$3 m=$1/mnt e n
    local k=(make -C "$proj/$ksrc" O="$proj/$kobj" ARCH=arm64 CROSS_COMPILE=aarch64-linux-android-
        CC="$here/ccrel aarch64-linux-android-gcc" HOSTCFLAGS="-O2 -fcommon -std=gnu89 -w" -j"${FUNEOS_A105_JOBS:-6}")
    mount -t tmpfs tmpfs "$m"
    mount --make-unbindable "$m"
    for e in /mnt/*; do
        n=${e##*/}
        if [[ -L $e ]]; then
            ln -s "$(readlink "$e")" "$m/$n"
        elif [[ -d $e ]]; then
            mkdir "$m/$n"
            mount --rbind "$e" "$m/$n"
        else
            touch "$m/$n"
            mount --bind "$e" "$m/$n"
        fi
    done
    mkdir -p "$m${proj#/mnt}"
    mount --bind "$w/tree" "$m${proj#/mnt}"
    mount --move "$m" /mnt
    hostname "$host"
    [[ $(hostname) == "$host" ]] || die "hostname reads $(hostname), want $host"
    export PATH=$tc/bin:$PATH CCREL_BASE=$proj KBUILD_BUILD_USER=slave KBUILD_BUILD_HOST=$host
    export KBUILD_BUILD_VERSION=$rev LOCALVERSION=-g69dd21e DTB_FILE_NAME=$dtb
    cd "$proj/$ksrc" && export PWD
    "${k[@]}" android_dmp1_defconfig
    cat "$here/config.fragment" >> "$proj/$kobj/.config"
    "${k[@]}" olddefconfig
    [[ $(md5sum < "$proj/$kobj/.config" | cut -c1-32) == "$cfg" ]] || die ".config is not the table's config $cfg"
    KBUILD_BUILD_TIMESTAMP="Wed Oct 20 06:37:59 UTC 2021" "${k[@]}" usr/
    KBUILD_BUILD_TIMESTAMP="Wed Oct 20 06:40:23 UTC 2021" "${k[@]}" Image modules dtbs
}

if [[ ${1:-} == --ns ]]; then
    ns "$2" "$3" "$4"
    exit 0
fi
if [[ ${1:-} == hash ]]; then
    (($# == 1)) || usage
    tree_hash
    exit 0
fi

mode=all
if [[ ${1:-} == tree ]]; then
    mode=tree
    shift
fi
[[ $# == 2 || ( $# == 3 && $mode == all ) ]] || usage
w=$1
tgz=$2
table=${3:-$here/kernel.txt}
[[ -n ${3:-} || -f $table ]] || table=$here/../../../kernel/boards/a105/kernel.txt
[[ ! -e $w ]] || die "$w exists, give a fresh work dir"
[[ -f $tgz ]] || die "no tarball $tgz"
[[ $mode == tree || -f $table ]] || die "no kernel table $table"
echo "$sha  $tgz" | sha256sum -c --status || die "sha256 mismatch for $tgz"
if [[ $mode == all ]]; then
    [[ -n $tc ]] || die "FUNEOS_A105_TC is not set: the dir of the android-9.0.0_r61 aarch64 gcc 4.9"
    tcdir=$(cd "$tc" && pwd) || die "no toolchain dir $tc"
    tc=$tcdir
    export FUNEOS_A105_TC=$tc
    gccv=$("$tc/bin/aarch64-linux-android-gcc" --version) || die "$tc gcc --version failed"
    gccv=$(sed -n 1p <<< "$gccv")
    [[ -n $gccv ]] || die "$tc gcc --version prints nothing"
    [[ $gccv == *'4.9.x 20150123 (prerelease)'* ]] || die "$tc is not the android-9.0.0_r61 aarch64 gcc 4.9"
fi

names=$(grep -v -e '^#' -e '^$' "$here/patches/series" | LC_ALL=C sort)
[[ $names == "$(find "$here/patches" -name '*.patch' -printf '%f\n' | LC_ALL=C sort)" ]] ||
    die "patches/series and the patch files in patches/ differ"

mkdir -p "$w/tree"
w=$(cd "$w" && pwd)
src=$w/tree/$ksrc
tar -xzf "$tgz" -C "$w/tree" "./$ksrc"
n=0
while read -r p; do
    [[ -z $p || $p == '#'* ]] && continue
    patch -p1 -F0 -N -s --batch --no-backup-if-mismatch -r - -d "$src" -i "$here/patches/$p" ||
        die "$p does not apply"
    n=$((n + 1))
done < "$here/patches/series"
echo "applied $n patches: $src"
[[ $mode == all ]] || exit 0

rev=$(awk '$1 == "rev" {print $2}' "$table")
release=$(awk '$1 == "release" {print $2}' "$table")
cfg=$(awk '$1 == "config" {print $2}' "$table")
[[ -n $rev && -n $release && -n $cfg ]] || die "$table has no rev, release or config row"
mkdir -p "$w/mnt" "$w/tree/$kobj"
unshare -rmu --propagation private bash "$here/build.sh" --ns "$w" "$rev" "$cfg"

o=$w/tree/$kobj
[[ $(cat "$o/include/config/kernel.release") == "$release" ]] || die "kernel.release is not $release"
st=$w/stage
mkdir -p "$st/dtb" "$st/lib/modules/$release" "$w/depmod/lib/modules/$release"
cp "$o/arch/arm64/boot/Image" "$o/Module.symvers" "$st/"
cp "$o/.config" "$st/config"
cp "$o"/arch/arm64/boot/dts/sony/$dtb-[0-5].dtb "$st/dtb/"
"$tc/bin/aarch64-linux-android-strip" --strip-debug -o "$st/lib/modules/$release/wlan.ko" "$o/drivers/net/wireless/qcacld-2.0_sony/wlan.ko"
cp "$st/lib/modules/$release/wlan.ko" "$w/depmod/lib/modules/$release/"
depmod -b "$w/depmod" "$release"
cp "$w/depmod/lib/modules/$release/modules.dep" "$st/lib/modules/$release/"

bad=0
while read -r f m; do
    case $f in
        dir | rev | release) continue ;;
    esac
    got=missing
    [[ ! -f $st/$f ]] || got=$(md5sum < "$st/$f" | cut -c1-32)
    if [[ $got == "$m" ]]; then
        echo "ok   $f $got"
    else
        echo "FAIL $f $got, want $m"
        bad=1
    fi
done < "$table"
((bad == 0)) || die "$st does not match $table"
echo "$st matches $table"
got=$(tree_hash)
echo "$got" > "$st/ktree"
echo "$st/ktree $got"
recipe=$here/../image.conf
[[ -f $recipe ]] || exit 0
m=$(awk '$1 == "ktree" {print $2}' "$recipe")
[[ $got == "$m" ]] || die "$here hashes to $got, the ktree line of $recipe is ${m:-missing}"
echo "$here matches the ktree line of $recipe"
