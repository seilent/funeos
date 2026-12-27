#!/usr/bin/env bash
set -euo pipefail

jobs=$1 hash=$2 dev=${3:-}
k=/kernel
o=/out
a=$o/ap80${dev:+-$dev}
sdk=$o/sdk
src=$o/tree-ap80
defconfig=halley2_linux_sfcnand_ubi_defconfig
patches=(
    0005-usb-gadget-configfs-usb_gadget-class-and-soft_discon.patch
    0006-usb-gadget-mass_storage-inquiry_string-in-configfs.patch
    0008-usb-gadget-uac_sa-the-USB-DAC-function.patch
    0013-mm-set-no-page-block-aside-when-one-is-most-of-a-zone.patch
    0015-ALSA-pcm-705600-Hz-as-on-the-vendor-kernel.patch
    0018-usb-gadget-uac-sa-safety.patch
    0027-usb-dwc2-new-ctrl-buff-holds-back-to-back-setups.patch
    0118-exfat-free-an-inode-after-an-RCU-grace-period.patch
    0119-tcp-limit-payload-size-of-sacked-skbs.patch
    0120-tcp-tcp_fragment-should-apply-sane-memory-limits.patch
    0121-tcp-add-tcp_min_snd_mss-sysctl.patch
    0122-tcp-enforce-tcp_min_snd_mss-in-tcp_mtu_probing.patch
    0123-tcp-avoid-collapses-in-tcp_prune_queue-if-possible.patch
    0124-tcp-detect-malicious-patterns-in-tcp_collapse_ofo_queue.patch
    0125-tcp-increment-sk_drops-for-dropped-rx-packets.patch
    0126-tcp-use-an-RB-tree-for-ooo-receive-queue.patch
    0127-tcp-free-batches-of-packets-in-tcp_prune_ofo_queue.patch
    0129-dma-ingenic-drop-the-cyclic-descriptor-from-the-tasklet-when-it-is-freed.patch
    v1-kbuild-gzip-n.patch
    ap80-dts.patch
    ap80-x1000-wdt.patch
    ap80-x1000-reset.patch
    ap80-sfc.patch
    ap80-progress.patch
    ap80-usbphy.patch
    ap80-axp.patch
    ap80-gauge.patch
    ap80-jack.patch
    ap80-rtc.patch
    ap80-fb.patch
    ap80-pwm.patch
    ap80-ring.patch
    ap80-touch.patch
    ap80-i2sclk.patch
    ap80-aic.patch
    ap80-es9218.patch
)
frags=(base ${dev:+"$dev"})
level=m2
[[ $dev != initramfs ]] || level=m1
guard='^CONFIG_[A-Z0-9_]*(MTD|NAND|SFC|UBI|UBIFS|CMDLINE|WATCHDOG|WDT|RTC|EFUSE|AP80|PANIC)[A-Z0-9_]*='

if [[ ! -f $sdk/.ok ]]; then
    echo "kernel: extracting the SDK kernel and toolchain"
    rm -rf "$sdk"
    mkdir -p "$sdk"
    tar --no-same-owner -I lbzip2 -xf /sdk.tar.bz2 -C "$sdk" --strip-components=1 --exclude=.git --wildcards \
        '*/kernel/kernel-4.4.94/*' '*/prebuilts/toolchains/mips-gcc720-glibc229/*'
    touch "$sdk/.ok"
fi
export PATH=$sdk/prebuilts/toolchains/mips-gcc720-glibc229/bin:$PATH
command -v mips-linux-gnu-gcc > /dev/null || { echo "kernel: no toolchain in $sdk" >&2; exit 1; }
mkdir -p "$a"
rm -f "$a/report.txt" "$a/xImage"
[[ $dev != initramfs || -f $a/initramfs/initramfs.cpio ]] || { echo "kernel: no initramfs in $a/initramfs" >&2; exit 1; }

pf=(-p1 -s -F0 -N --batch --no-backup-if-mismatch)
stamp=$(cd "$k/patches" && { echo "patch ${pf[*]}"; sha256sum "${patches[@]}"; } | sha256sum | cut -c1-64)
fresh=incremental
if [[ $(cat "$src/.funeos-patches" 2> /dev/null) != "$stamp" ]]; then
    fresh=fresh
    echo "kernel: fresh ap80 tree (patch set changed or no tree)"
    rm -rf "$src"
    mkdir -p "$src"
    rsync -a "$sdk/kernel/kernel-4.4.94/" "$src/"
fi
cd "$src"
epoch=${SOURCE_DATE_EPOCH:?}
MK=(make ARCH=mips CROSS_COMPILE=mips-linux-gnu- "HOSTCC=gcc -fcommon" KBUILD_BUILD_USER=funeos KBUILD_BUILD_HOST=funeos
    KBUILD_BUILD_VERSION=1 "KBUILD_BUILD_TIMESTAMP=$(date -u -d "@$epoch" '+%a %b %e %H:%M:%S UTC %Y')")
if [[ $fresh == fresh ]]; then
    "${MK[@]}" mrproper > /dev/null
    printf '+\n' > .scmversion
    for p in "${patches[@]}"; do
        echo "kernel: patch $p"
        patch "${pf[@]}" < "$k/patches/$p"
    done
    echo "$stamp" > .funeos-patches
fi
cmp -s "$k/dts/ap80.dts" arch/mips/boot/dts/ingenic/ap80.dts || cp "$k/dts/ap80.dts" arch/mips/boot/dts/ingenic/ap80.dts

"${MK[@]}" "$defconfig" > /dev/null
files=()
for f in "${frags[@]}"; do
    files+=("$k/configs/ap80-$f.config")
done
./scripts/kconfig/merge_config.sh -m -O . .config "${files[@]}" | grep -E '^(Value|Previous|New|WARNING|warning)' || true
"${MK[@]}" olddefconfig > /dev/null

declare -A want from
opts=()
for f in "${frags[@]}"; do
    while IFS= read -r line; do
        case $line in
            CONFIG_*=*) opt=${line%%=*} ;;
            "# CONFIG_"*" is not set") opt=${line#\# } opt=${opt%% *} line= ;;
            *) continue ;;
        esac
        [[ -v from[$opt] ]] || opts+=("$opt")
        want[$opt]=$line
        from[$opt]=$f
    done < "$k/configs/ap80-$f.config"
done
lost=0
for opt in "${opts[@]}"; do
    have=$(grep -E "^$opt=" .config || true)
    if [[ $have != "${want[$opt]}" ]]; then
        echo "kernel: ap80-${from[$opt]}.config asked '${want[$opt]:-$opt off}', got '${have:-off}'"
        lost=1
    fi
done
(( lost == 0 )) || { echo "kernel: requested options did not stick" >&2; exit 1; }
echo "kernel: options ok"

echo "kernel: make -j$jobs xImage"
"${MK[@]}" -j"$jobs" xImage
cp arch/mips/boot/zcompressed/xImage "$a/xImage.new"
cp System.map "$a/System.map"
cp .config "$a/config"
cp arch/mips/boot/dts/ingenic/ap80.dtb "$a/ap80.dtb"
mips-linux-gnu-objdump -d arch/mips/boot/zcompressed/head.o > "$a/head.dis"
mips-linux-gnu-objcopy -O binary -j .text arch/mips/boot/zcompressed/head.o "$a/head.text"
grep -E "$guard" .config > "$a/config-guard.txt"
python3 "$k/ap80check.py" --config "$a/config" --ximage "$a/xImage.new" --head-dis "$a/head.dis" \
    --head-text "$a/head.text" --dtb "$a/ap80.dtb" --level "$level" | tee "$a/check.txt"
mv "$a/xImage.new" "$a/xImage"
{
    echo "tree $hash"
    echo "level ap80"
    echo "configs ${frags[*]}"
    echo "patches $stamp"
    echo "build $fresh"
    echo "uname $(sed -n 's/.*UTS_RELEASE "\(.*\)"/\1/p' include/generated/utsrelease.h) $(sed -n 's/.*UTS_VERSION "\(.*\)"/\1/p' include/generated/compile.h)"
    [[ $dev != initramfs ]] || echo "initramfs $(stat -c %s "$a/initramfs/initramfs.cpio") $(md5sum < "$a/initramfs/initramfs.cpio" | cut -c1-32)"
    echo "xImage $(stat -c %s "$a/xImage") $(md5sum < "$a/xImage" | cut -c1-32)"
    sed -n 's/^check: //p' "$a/check.txt"
} > "$a/report.txt"
echo "kernel: ok"
