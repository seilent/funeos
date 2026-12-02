#!/usr/bin/env bash
set -euo pipefail

target=$1 jobs=$2
s=/spl
o=/out
sdk=$o/sdk
top=ingenic-linux-kernel4.4.94-x1600-v6.0-20240606
b=$o/$target

if [[ ! -f $sdk/.ok ]]; then
    echo "spl: extracting the SDK u-boot and toolchain"
    rm -rf "$sdk"
    mkdir -p "$sdk"
    tar --no-same-owner -I lbzip2 -xf /sdk.tar.bz2 -C "$sdk" --strip-components=1 --exclude=.git \
        "$top/u-boot" "$top/prebuilts/toolchains/mips-gcc720-glibc229"
    touch "$sdk/.ok"
fi
export PATH=$sdk/prebuilts/toolchains/mips-gcc720-glibc229/bin:$PATH
command -v mips-linux-gnu-gcc > /dev/null || { echo "spl: no toolchain in $sdk" >&2; exit 1; }

rm -rf "$b"
mkdir -p "$b"
case $target in
    r1 | v1)
        cp -a "$sdk/u-boot" "$b/tree"
        cd "$b/tree"
        for p in "$s"/patches/*.patch; do
            echo "spl: patch $(basename "$p")"
            patch -p1 -s --fuzz=0 < "$p"
        done
        make CROSS_COMPILE=mips-linux-gnu- "funeos_x1600_${target}_config"
        make CROSS_COMPILE=mips-linux-gnu- -j"$jobs"
        cp spl/u-boot-spl.bin "$b/out.bin"
        ;;
    repair-*)
        board=${target#repair-}
        : "${REPAIR_REC:?repair needs REPAIR_REC}" "${REPAIR_DUMP:?repair needs REPAIR_DUMP}"
        cp -a "$sdk/u-boot" "$b/tree"
        cd "$b/tree"
        hookskip=0
        for p in "$s"/patches/*.patch; do
            bn=$(basename "$p")
            if grep -q spl_stage2_hook "$p"; then
                echo "spl: skip $bn (stage-2 hook out of repair)"
                hookskip=1
                continue
            fi
            echo "spl: patch $bn"
            patch -p1 -s --fuzz=0 < "$p"
        done
        [[ $hookskip == 1 ]] || { echo "spl: no stage-2 hook patch (spl_stage2_hook) to skip" >&2; exit 1; }
        python3 "$s/repair-gen.py" "$b/tree" "$REPAIR_REC" "$REPAIR_DUMP" "$board" "$b/repair.patch"
        make CROSS_COMPILE=mips-linux-gnu- "funeos_x1600_${board}_config"
        make CROSS_COMPILE=mips-linux-gnu- -j"$jobs"
        objd=$(mips-linux-gnu-objdump -d spl/u-boot-spl)
        if grep -Ewq '0x5800|22528' <<< "$objd"; then
            echo "spl: repair SPL materializes CONFIG_SPIFLASH_PART_OFFSET (0x5800): get_partitions still reads the flash table" >&2
            exit 1
        fi
        syms=$(mips-linux-gnu-nm spl/u-boot-spl)
        if grep -q ' spl_stage2_hook$' <<< "$syms"; then
            echo "spl: repair SPL links spl_stage2_hook" >&2
            exit 1
        fi
        if grep -q ' spl_adc_key_kernel2$' <<< "$syms"; then
            echo "spl: repair SPL links spl_adc_key_kernel2" >&2
            exit 1
        fi
        mp=$(sed -n 's/^#define CONFIG_CLK_IGNORE_UNUSED " \(mtdparts=sfc_nand:[^ ]*\) funeos\.spl=repair "$/\1/p' \
            include/configs/funeos_x1600.h)
        nr=$(grep -a -o -F funeos.spl=repair spl/u-boot-spl.bin | wc -l || true)
        nmp=$(grep -a -o -F " $mp funeos.spl=repair " spl/u-boot-spl.bin | wc -l || true)
        if [[ -z $mp || $mp == *$'\n'* || $nr == 0 || $nmp != "$nr" ]]; then
            echo "spl: repair SPL carries '$mp' on $nmp of its $nr funeos.spl=repair command lines" >&2
            exit 1
        fi
        cp spl/u-boot-spl.bin "$b/out.bin"
        ;;
    *)
        mips-linux-gnu-gcc -EL -march=mips32r2 -mno-abicalls -fno-pic -nostdlib -static -Wl,--build-id=none \
            -T "$s/stages/stage.lds" -o "$b/stage.elf" "$s/stages/head.S" "$s/stages/$target.S"
        mips-linux-gnu-objcopy -O binary -j .text "$b/stage.elf" "$b/out.bin"
        ;;
esac
echo "spl: built $target"
