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
    *)
        mips-linux-gnu-gcc -EL -march=mips32r2 -mno-abicalls -fno-pic -nostdlib -static -Wl,--build-id=none \
            -T "$s/stages/stage.lds" -o "$b/stage.elf" "$s/stages/head.S" "$s/stages/$target.S"
        mips-linux-gnu-objcopy -O binary -j .text "$b/stage.elf" "$b/out.bin"
        ;;
esac
echo "spl: built $target"
