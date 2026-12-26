#!/usr/bin/env bash
set -euo pipefail

b=$1 kind=$2 jobs=$3
a=/a
k=/k
export PATH=/tc/bin:$PATH LC_ALL=C TZ=UTC

row() {
    sed -n "s/^$1 $2 //p" "$a/kernel.txt"
}

s=$k/kernel
mkdir -p "$s"
tar --no-same-owner -xzf /gpl.tar.gz -C "$s"
pr=$(sed -n 's/^CONFIG_ARCH_MTK_PROJECT="\(.*\)"$/\1/p' /stock/config)
o=$k/out/target/product/$pr/obj/KERNEL_OBJ
up=../../../../../../kernel
m=$s/arch/arm/mach-mt8590
mkdir -p "$o"
[[ ! -e $m/$pr/common/partition_define.h ]] || { echo "kernel: $pr has a partition table in the source" >&2; exit 1; }
python3 -I "$a/part.py" /stock "$m" "$k/part"
mkdir -p "$m/$pr/common"
cp "$k"/part/*.h "$m/$pr/common/"

banner=$(cat /stock/banner)
if [[ $kind == sony ]]; then
    user=slave
    host=$(sed -E 's/^Linux version [^ ]+ \(slave@([a-z0-9]+)\).*/\1/' <<< "$banner")
    stamp=$(sed -E 's/.* PREEMPT (.*)$/\1/' <<< "$banner")
    fs=@$(row "$b" initramfs) version=1 mali=$(row "$b" mali) date=$(row "$b" date) time=$(row "$b" time)
    id=("LDFLAGS_BUILD_ID=--build-id=0x$(row "$b" buildid)")
    cp /stock/config "$o/.config"
else
    for p in "$a"/patches/*.patch; do
        [[ -f $p ]] || continue
        patch -d "$s" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
            { echo "kernel: ${p##*/} does not apply clean to Sony's tree" >&2; exit 1; }
    done
    user=funeos host=$b
    stamp=$(row own stamp)
    fs=$stamp version=$(row own version) mali=$stamp date=$(row own date) time=$(row own time)
    id=()
    sed 's|^\(CONFIG_CMDLINE="\)console=tty0 console=ttyMT3,921600n1 root=/dev/ram |\1console=/dev/null root=/dev/ram |' \
        /stock/config > "$o/.config"
fi
cp "$o/.config" "$k/config.want"
printf '#undef __DATE__\n#undef __TIME__\n#define __DATE__ "%s"\n#define __TIME__ "%s"\n' "$date" "$time" > "$k/date.h"
v="\$() API_VERSION= REPO_URL= REVISION= CHANGED_REVISION= CHANGE_DATE= BUILD_DATE=$mali BUILD=debug TARGET_PLATFORM="
v+=" MALI_PLATFORM= KDIR= OS_MEMORY_KERNEL_BUFFER_SIZE_IN_MB=16 USING_UMP= USING_PROFILING= USING_INTERNAL_PROFILING="
v+=" USING_GPU_UTILIZATION=1 USING_DVFS= USING_DMA_BUF_FENCE =  MALI_UPPER_HALF_SCHEDULING=1"
MK=(make -C "$o" -f "$up/Makefile" "KBUILD_SRC=$up" ARCH=arm CROSS_COMPILE=arm-eabi- "HOSTCC=gcc -fcommon" LOCALVERSION=
    MTK_TB_WIFI_3G_MODE=WIFI_ONLY MTK_CM4_SUPPORT=yes TARGET_BUILD_VARIANT=userdebug MTK_TABLET_HARDWARE=mt8590
    "KBUILD_BUILD_USER=$user" "KBUILD_BUILD_HOST=$host" "KBUILD_BUILD_VERSION=$version" "VERSION_STRINGS=$v"
    "KCPPFLAGS=-include $k/date.h -Wno-builtin-macro-redefined" "${id[@]}")
"${MK[@]}" olddefconfig > /dev/null
diff <(grep -E '^(# )?CONFIG_' "$k/config.want") <(grep -E '^(# )?CONFIG_' "$o/.config") >&2 ||
    { echo "kernel: make moved lines of the $b config" >&2; exit 1; }
"${MK[@]}" "KBUILD_BUILD_TIMESTAMP=$fs" -j"$jobs" usr/
"${MK[@]}" "KBUILD_BUILD_TIMESTAMP=$stamp" -j"$jobs" zImage
cp "$o/arch/arm/boot/zImage" "$o/arch/arm/boot/Image" "$o/System.map" "$k/"
cp "$o/.config" "$k/config"

cd "$o"
find . -name '.*.o.cmd' ! -path './scripts/*' -print0 | xargs -0 grep -l '^source_' | sed -E 's|^\./(.*/)?\.([^/]+)\.cmd$|\1\2|' |
    sort > "$k/objs"
xargs -a "$k/objs" -P "$jobs" -I '{}' bash -c \
    't=$(mktemp) && arm-eabi-objcopy -g "$1" "$t" && echo "$(sha256sum < "$t" | cut -c1-64) $1" && rm "$t"' bash '{}' |
    sort -k 2 > "$k/objs.txt"
[[ $(wc -l < "$k/objs") == "$(wc -l < "$k/objs.txt")" ]] || { echo "kernel: an object was not read" >&2; exit 1; }
cd /
for f in arch/arm/kernel/vmlinux.lds arch/arm/boot/compressed/vmlinux.lds .vmlinux.cmd arch/arm/boot/compressed/.vmlinux.cmd; do
    echo "$(sed -E 's/--build-id(=0x[0-9a-f]+)?//' "$o/$f" | sha256sum | cut -c1-64) $f"
done >> "$k/objs.txt"
rm -rf "${s:?}" "${k:?}/out" "$k/objs"
echo "kernel: $b $kind zImage $(stat -c %s "$k/zImage"), $(wc -l < "$k/objs.txt") objects and link files"
