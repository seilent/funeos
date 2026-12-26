#!/usr/bin/env bash
set -euo pipefail

level=$1 jobs=$2 hash=$3
k=/kernel
o=/out
sdk=$o/sdk
src=$o/tree
defconfig=x1600_halley6_module_base_linux_sfc_nand_defconfig
dts=arch/mips/boot/dts/ingenic/x1600_halley6_module_base.dts
case $level in
    parity) frags=(required parity fs) ;;
    all) frags=(required parity fs ram cpufreq pstore seccomp usbnet) ;;
    abineg) frags=() ;;
    *) echo "kernel: level $level, want parity, all or abineg" >&2; exit 2 ;;
esac
guard='^CONFIG_([A-Z0-9_]*(MTD|NAND|SFC|UBI|UBIFS|LZO|DEFLATE|ZLIB)[A-Z0-9_]*|(MIPS_)?CMDLINE[A-Z0-9_]*)='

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
if [[ $level == abineg ]]; then
    python3 "$k/abi.py" negatives --kernel "$k" --out "$o" --jobs "$jobs"
    exit 0
fi
rm -f "$o/report.txt" "$o/r1/report.txt"

pf=(-p1 -s -F0 -N --batch --no-backup-if-mismatch)
stamp=$(cd "$k/patches" && { echo "patch ${pf[*]}"; ls 0*.patch v1-*.patch | LC_ALL=C sort | xargs sha256sum; } |
    sha256sum | cut -c1-64)
fresh=incremental
if [[ $(cat "$src/.funeos-patches" 2> /dev/null) != "$stamp" ]]; then
    fresh=fresh
    echo "kernel: fresh tree (patch set changed or no tree)"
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
    for p in "$k"/patches/0*.patch "$k"/patches/v1-*.patch; do
        echo "kernel: patch $(basename "$p")"
        patch "${pf[@]}" < "$p"
    done
    echo "$stamp" > .funeos-patches
fi

"${MK[@]}" "$defconfig" > /dev/null
dtc -q -I dtb -O dts -o "$o/stock.dts" "$o/stock/stock.dtb"
sed -i 's/\\0/", "/g' "$o/stock.dts"
dtsrc=$o/stock.dts
if [[ $level == all ]]; then
    cat "$o/stock.dts" "$k/dts/v1-ramoops.dtsi" > "$o/funeos.dts"
    dtsrc=$o/funeos.dts
fi
cmp -s "$dtsrc" "$dts" || cp "$dtsrc" "$dts"
"${MK[@]}" olddefconfig > /dev/null
merge() {
    local f files=()
    for f in "$@"; do
        files+=("$k/configs/v1-$f.config")
    done
    ./scripts/kconfig/merge_config.sh -m -O . .config "${files[@]}" | grep -E '^(Value|Previous|New|WARNING|warning)' || true
    "${MK[@]}" olddefconfig > /dev/null
}
merge required parity fs
cp .config "$o/config-parity.new"
(( ${#frags[@]} == 3 )) || merge "${frags[@]:3}"

lost=0
declare -A last lastv
for f in "${frags[@]}"; do
    while IFS= read -r line; do
        case $line in
            CONFIG_*=*) opt=${line%%=*} want=$line ;;
            "# CONFIG_"*" is not set") opt=${line#\# } opt=${opt%% *} want= ;;
            *) continue ;;
        esac
        last[$opt]=$f lastv[$opt]=$want
    done < "$k/configs/v1-$f.config"
done
for f in "${frags[@]}"; do
    while IFS= read -r line; do
        case $line in
            CONFIG_*=*) opt=${line%%=*} want=$line ;;
            "# CONFIG_"*" is not set") opt=${line#\# } opt=${opt%% *} want= ;;
            *) continue ;;
        esac
        if [[ $f == required && ${lastv[$opt]} != "$want" ]]; then
            echo "kernel: v1-${last[$opt]}.config overrides v1-required.config's '${want:-$opt off}'"
            lost=1
        fi
        [[ ${last[$opt]} == "$f" ]] || continue
        have=$(grep -E "^$opt=" .config || true)
        if [[ $have != "$want" ]]; then
            echo "kernel: v1-$f.config asked '${want:-$opt off}', got '${have:-off}'"
            lost=1
        fi
    done < "$k/configs/v1-$f.config"
done
(( lost == 0 )) || { echo "kernel: requested options did not stick" >&2; exit 1; }
for opt in PREEMPT MODULE_UNLOAD CPU_MIPS32_R2 32BIT; do
    grep -q "^CONFIG_$opt=y" .config || { echo "kernel: CONFIG_$opt must be y" >&2; exit 1; }
done
! grep -q '^CONFIG_MODVERSIONS=y' .config || { echo "kernel: MODVERSIONS refuses the vendor modules" >&2; exit 1; }
! grep -qE '^CONFIG_(JUMP_LABEL|FTRACE|DYNAMIC_FTRACE|KPROBES|UPROBES|KGDB)=y' .config || { echo "kernel: JUMP_LABEL, FTRACE, KPROBES, UPROBES and KGDB rewrite code that funeos-ktext checks" >&2; exit 1; }
! grep -qE '^CONFIG_CMDLINE_(BOOL|OVERRIDE)=y' .config || { echo "kernel: CMDLINE_BOOL and CMDLINE_OVERRIDE must be off" >&2; exit 1; }
grep -q '^CONFIG_MIPS_CMDLINE_FROM_BOOTLOADER=y' .config || { echo "kernel: MIPS_CMDLINE_FROM_BOOTLOADER must be y" >&2; exit 1; }
diff <(grep -E "$guard" "$o/config-parity.new") <(grep -E "$guard" .config) ||
    { echo "kernel: MTD, NAND, SFC, UBI, UBIFS, CMDLINE, LZO, DEFLATE or ZLIB options differ from parity" >&2; exit 1; }
echo "kernel: options ok, $(grep -cE "$guard" .config) MTD, NAND, SFC, UBI, UBIFS, CMDLINE, LZO, DEFLATE and ZLIB lines equal parity"

echo "kernel: make -j$jobs xImage"
"${MK[@]}" -j"$jobs" xImage
mods=$o/modules.new
rm -rf "$mods" "$o/ext"
mkdir -p "$mods" "$o/ext"
if grep -q '=m$' .config; then
    "${MK[@]}" -j"$jobs" modules
    sed 's|^kernel/||' modules.order | xargs -r cp -t "$mods/"
fi
for d in "$k"/modules/*/; do
    [[ $level == all && -f $d/Makefile ]] || continue
    m=$(basename "$d")
    cp -r "$d" "$o/ext/$m"
    "${MK[@]}" M="$o/ext/$m" modules
    cp "$o/ext/$m"/*.ko "$mods/"
done
if [[ $level == all ]]; then
    m=codec_cs43198_dual
    cp -r "$k/modules/$m" "$o/ext/$m-dev"
    echo 'ccflags-y += -DCS43198_DEV' >> "$o/ext/$m-dev/Makefile"
    "${MK[@]}" M="$o/ext/$m-dev" modules
    mkdir -p "$mods/dev"
    cp "$o/ext/$m-dev/$m.ko" "$mods/dev/"
    for f in "$mods/$m.ko" "$mods/dev/$m.ko"; do
        syms=$(mips-linux-gnu-objdump -t "$f" |
            awk '$NF ~ /^__param_(warm_trim|trims|loads|drops|trim_floor|trim_age|codec_trace|trim_verify|fail_next|status_read|poke)$/ {print $NF}' |
            LC_ALL=C sort | tr '\n' ' ')
        lit=$(strings -a "$f" | awk '$0 == "cs43198_dai_prepare pcm trimmed" {n++} END {print n + 0}')
        tr_n=$(strings -a "$f" | awk '/xfers, wall/ {n++} END {print n + 0}')
        want='__param_drops __param_loads __param_trims __param_warm_trim ' tw=0
        if [[ $f == */dev/* ]]; then
            want='__param_codec_trace __param_drops __param_fail_next __param_loads __param_poke __param_status_read '
            want+='__param_trim_age __param_trim_floor __param_trim_verify __param_trims __param_warm_trim ' tw=1
        fi
        [[ $lit -ge 1 && $syms == "$want" && $((tr_n > 0)) == "$tw" ]] ||
            { echo "kernel: ${f#"$mods"/}: trimmed line $lit, params '$syms', trace $tr_n" >&2; exit 1; }
        echo "check: ${f#"$mods"/}: the trimmed line, params ${syms% }, prepare trace $tr_n"
    done
    dev_need=$(comm -13 <(mips-linux-gnu-nm -u "$mods/$m.ko" | awk '{print $NF}' | sort -u) \
        <(mips-linux-gnu-nm -u "$mods/dev/$m.ko" | awk '{print $NF}' | sort -u) | tr '\n' ' ')
    for s in $dev_need; do
        grep -q " __ksymtab_$s\$" System.map ||
            { echo "kernel: dev/$m.ko imports $s, which the kernel does not export" >&2; exit 1; }
    done
    echo "check: dev/$m.ko extra imports, all kernel exports: ${dev_need:-none}"
fi
r1mods=$o/r1-modules.new
rm -rf "$r1mods"
if [[ $level == all ]]; then
    mkdir -p "$r1mods"
    for d in "$k"/boards/r1/modules/*/; do
        [[ -f $d/Makefile ]] || continue
        m=$(basename "$d")
        cp -r "$d" "$o/ext/r1-$m"
        echo "ccflags-y += -I$k/boards/r1/include" >> "$o/ext/r1-$m/Makefile"
        [[ $m != codec_cs43131 ]] || echo "ccflags-y += -I$k/modules/codec_rules" >> "$o/ext/r1-$m/Makefile"
        "${MK[@]}" M="$o/ext/r1-$m" modules
        cp "$o/ext/r1-$m"/*.ko "$r1mods/"
        if [[ $m == codec_cs43131 ]]; then
            cp -r "$d" "$o/ext/r1-$m-dev"
            printf 'ccflags-y += -I%s/boards/r1/include -I%s/modules/codec_rules -DCS43131_DEV\n' "$k" "$k" \
                >> "$o/ext/r1-$m-dev/Makefile"
            "${MK[@]}" M="$o/ext/r1-$m-dev" modules
            mkdir -p "$r1mods/dev"
            cp "$o/ext/r1-$m-dev/$m.ko" "$r1mods/dev/"
        fi
    done
    for f in "$r1mods/codec_cs43131.ko" "$r1mods/dev/codec_cs43131.ko"; do
        syms=$(mips-linux-gnu-objdump -t "$f" |
            awk '$NF ~ /^__param_(warm_trim|reset_pulse|trim_age|poke|fail_next|pulse_after)$/ {print $NF}' | sort |
            tr '\n' ' ')
        ctl=$(strings -a "$f" | awk '$0 == "PATHS_SETTLED" {n++} END {print n + 0}')
        tr_n=$(strings -a "$f" | awk '/xfers, wall/ {n++} END {print n + 0}')
        want= tw=0
        if [[ $f == */dev/* ]]; then
            want='__param_fail_next __param_poke __param_pulse_after __param_reset_pulse __param_trim_age '
            want+='__param_warm_trim ' tw=1
        fi
        [[ $ctl -ge 1 && $syms == "$want" && $((tr_n > 0)) == "$tw" ]] ||
            { echo "kernel: ${f#"$r1mods"/}: PATHS_SETTLED $ctl, dev params '$syms', trace $tr_n" >&2; exit 1; }
        echo "check: r1: ${f#"$r1mods"/}: PATHS_SETTLED, dev params ${syms:-none}, prepare trace $tr_n"
    done
    cp -r "$k/modules/soc_aic" "$o/ext/r1-soc_aic"
    printf 'ccflags-y += -DAIC_CODEC_OPS -I%s/boards/r1/include\n' "$k" >> "$o/ext/r1-soc_aic/Makefile"
    "${MK[@]}" M="$o/ext/r1-soc_aic" modules
    cp "$o/ext/r1-soc_aic/soc_aic.ko" "$r1mods/"
    syms=$(mips-linux-gnu-objdump -t "$r1mods/soc_aic.ko" |
        awk '$NF ~ /^__param_(drain_order|drain_settle_us|force_fallback)$/ {print $NF}' | sort | tr '\n' ' ')
    dtc=$(mips-linux-gnu-nm -u "$r1mods/soc_aic.ko" | awk '$NF == "ingenic_dma_read_dtc" {n++} END {print n + 0}')
    [[ $syms == '__param_drain_order __param_drain_settle_us __param_force_fallback ' && $dtc == 1 ]] ||
        { echo "kernel: r1 soc_aic.ko: drain params '$syms', ingenic_dma_read_dtc imports $dtc" >&2; exit 1; }
    aicdrain="drain params ${syms% }, imports ingenic_dma_read_dtc"
    echo "check: r1: soc_aic.ko: $aicdrain"
    for f in "$mods/soc_aic.ko" "$r1mods/soc_aic.ko"; do
        syms=$(mips-linux-gnu-objdump -t "$f" | awk '$NF ~ /^__param_pos_/ {print $NF}' | LC_ALL=C sort | tr '\n' ' ')
        [[ $syms == '__param_pos_errs ' ]] || { echo "kernel: ${f#"$o"/}: position params '$syms'" >&2; exit 1; }
    done
    echo "check: soc_aic.ko, r1: soc_aic.ko: position params __param_pos_errs"
    cp -r "$k/modules/cst8xx_touch" "$o/ext/r1-cst8xx_touch"
    echo 'ccflags-y += -DCST_R1' >> "$o/ext/r1-cst8xx_touch/Makefile"
    "${MK[@]}" M="$o/ext/r1-cst8xx_touch" modules
    cp "$o/ext/r1-cst8xx_touch/cst8xx_touch.ko" "$r1mods/"
    for f in "$mods/cst8xx_touch.ko:TempoTec V1" "$r1mods/cst8xx_touch.ko:HiBy R1"; do
        desc=$(mips-linux-gnu-objcopy -O binary --only-section=.modinfo "${f%%:*}" /dev/stdout | tr '\0' '\n' |
            sed -n 's/^description=//p')
        [[ $desc == "CST8xx touch panel of the ${f#*:}" ]] ||
            { echo "kernel: ${f%%:*}: description '$desc', want the ${f#*:} build" >&2; exit 1; }
    done
    echo "check: r1: cst8xx_touch.ko: the CST_R1 build, the V1 build in modules"
    a=$o/ext/r1-aic8800
    rm -rf "$a" "$a-fw" "$o/r1-firmware.new"
    rm -rf "$o/firmware/aic8800D80"
    mkdir -p "$a" "$a-fw" "$o/r1-firmware.new/aic8800D80" "$o/firmware/aic8800D80"
    tar -xzf /aic8800.tar.gz -C "$a" --strip-components=6 --wildcards '*/src/SDIO/driver_fw/driver/aic8800/*'
    tar -xzf /aic8800.tar.gz -C "$a-fw" --strip-components=6 --wildcards '*/src/SDIO/driver_fw/fw/aic8800D80/*'
    for p in "$k"/boards/r1/aic8800/0*.patch; do
        patch -p1 -s --fuzz=0 -d "$a" < "$p"
    done
    "${MK[@]}" M="$a" CONFIG_PLATFORM_INGENIC=y 'CONFIG_AIC_FW_PATH="/lib/firmware/aic8800D80"' \
        KBUILD_EXTRA_SYMBOLS="$k/boards/r1/aic8800/hiby.symvers" modules
    for m in aic8800_bsp aic8800_btlpm aic8800_fdrv; do
        cp "$a/$m/$m.ko" "$r1mods/"
        cp "$a/$m/$m.ko" "$mods/"
    done
    syms=$(mips-linux-gnu-objdump -t "$r1mods/aic8800_bsp.ko" "$r1mods/aic8800_fdrv.ko" |
        awk '$NF ~ /^__param_(wlan_mmc_num|gpio_wlan_reg_on|sdio_clock|disable_5g)$/ {print $NF}' | sort | tr '\n' ' ')
    path=$(strings -a "$r1mods/aic8800_bsp.ko" | awk '$0 == "/lib/firmware/aic8800D80" {n++} END {print n + 0}')
    [[ $syms == '__param_disable_5g __param_gpio_wlan_reg_on __param_sdio_clock __param_wlan_mmc_num ' && $path -ge 1 ]] ||
        { echo "kernel: r1 aic8800: params '$syms', firmware path $path" >&2; exit 1; }
    while read -r sum f; do
        [[ $(md5sum < "$a-fw/$f" | cut -c1-32) == "$sum" ]] || { echo "kernel: aic8800D80 $f is not md5 $sum" >&2; exit 1; }
        cp "$a-fw/$f" "$o/r1-firmware.new/aic8800D80/"
        cp "$a-fw/$f" "$o/firmware/aic8800D80/"
    done < "$k/boards/r1/aic8800/firmware.txt"
    echo "check: r1: aic8800_bsp.ko, aic8800_fdrv.ko: params ${syms% }, $(wc -l < "$k/boards/r1/aic8800/firmware.txt") firmware files"
fi
rm -rf "$o/test.new"
if [[ $level == all ]]; then
    mkdir -p "$o/test.new"
    cp -r "$k/test/kdtest" "$o/ext/kdtest"
    "${MK[@]}" M="$o/ext/kdtest" modules
    cp "$o/ext/kdtest/kdtest.ko" "$o/test.new/"
    vm() { mips-linux-gnu-objcopy -O binary --only-section=.modinfo "$1" /dev/stdout | tr '\0' '\n' | grep '^vermagic='; }
    [[ $(vm "$o/test.new/kdtest.ko") == "$(vm "$o/modules.new/v1_cpufreq.ko")" ]] ||
        { echo "kernel: kdtest.ko vermagic differs from the built modules" >&2; exit 1; }
fi

cp arch/mips/boot/zcompressed/xImage "$o/xImage.new"
cp System.map "$o/System.map"
python3 "$k/ktext.py" make vmlinux "$o/ktext.sum"
cp .config "$o/config"
mv "$o/config-parity.new" "$o/config-parity"
rm -rf "$o/modules" "$o/test"
mv "$mods" "$o/modules"
[[ ! -d $o/test.new ]] || mv "$o/test.new" "$o/test"
mkdir -p "$o/firmware"
python3 "$k/hbc3000fw.py" /stock/module_driver/sa_sound_hbc3000.ko "$o/firmware/hbc3000.fw"
python3 "$k/check.py" "$k" "$o" /stock "$o/System.map" "$level" --values --params "$k/params.tsv"
gcc -O2 -Wall -Wextra -Werror -I"$k/modules/soc_aic" "$k/modules/soc_aic/period_test.c" -o "$o/period_test"
"$o/period_test" > "$o/period_test.txt" || { grep FAIL "$o/period_test.txt"; echo "kernel: period_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/period_test.txt")"
gcc -O2 -Wall -Wextra -Werror -I"$k/modules/sa_sound_hbc3000" "$k/modules/sa_sound_hbc3000/rates_test.c" -o "$o/rates_test"
"$o/rates_test" > "$o/rates_test.txt" || { grep FAIL "$o/rates_test.txt"; echo "kernel: rates_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/rates_test.txt")"
gcc -O2 -Wall -Wextra -Werror -I"$k/modules/codec_cs43198_dual" "$k/modules/codec_cs43198_dual/trim_test.c" -o "$o/trim_test"
"$o/trim_test" > "$o/trim_test.txt" || { grep FAIL "$o/trim_test.txt"; echo "kernel: trim_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/trim_test.txt")"
rm -rf "${o:?}/kstub"
mkdir -p "$o/kstub/linux"
for h in $(sed -n 's|^#include <linux/\(.*\)>$|\1|p' "$k/modules/sa_sound_switch/sa_sound_switch.c" \
    "$k/modules/keyboard_adc/keyboard_adc.c" "$k/modules/leds_sgm31324_add/leds_sgm31324_add.c" \
    "$k/modules/cw2015/cw2015.c" "$k/modules/cst8xx_touch/cst8xx_touch.c" \
    "$k/modules/sa_sound_hbc3000/sa_sound_hbc3000.c"); do
    mkdir -p "$(dirname "$o/kstub/linux/$h")"
    : > "$o/kstub/linux/$h"
done
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -I"$o/kstub" "$k/modules/sa_sound_switch/switch_test.c" \
    -o "$o/switch_test"
"$o/switch_test" > "$o/switch_test.txt" || { grep FAIL "$o/switch_test.txt"; echo "kernel: switch_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/switch_test.txt")"
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -std=gnu99 -I"$o/kstub" \
    "$k/modules/sa_sound_hbc3000/load_test.c" -o "$o/load_test"
"$o/load_test" > "$o/load_test.txt" || { grep FAIL "$o/load_test.txt"; echo "kernel: load_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/load_test.txt")"
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -I"$o/kstub" "$k/modules/keyboard_adc/keys_test.c" \
    -o "$o/keys_test"
"$o/keys_test" > "$o/keys_test.txt" || { grep FAIL "$o/keys_test.txt"; echo "kernel: keys_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/keys_test.txt")"
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -DKEYS_PLAIN -I"$o/kstub" \
    "$k/modules/keyboard_adc/keys_test.c" -o "$o/keys_plain_test"
"$o/keys_plain_test" > "$o/keys_plain_test.txt" ||
    { grep FAIL "$o/keys_plain_test.txt"; echo "kernel: keys_plain_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/keys_plain_test.txt")"
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -I"$o/kstub" "$k/modules/leds_sgm31324_add/led_test.c" \
    -o "$o/led_test"
"$o/led_test" > "$o/led_test.txt" || { grep FAIL "$o/led_test.txt"; echo "kernel: led_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/led_test.txt")"
gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -I"$o/kstub" "$k/modules/cw2015/gauge_test.c" \
    -o "$o/gauge_test"
"$o/gauge_test" > "$o/gauge_test.txt" || { grep FAIL "$o/gauge_test.txt"; echo "kernel: gauge_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/gauge_test.txt")"
for t in touch_test:-UCST_R1 touch_r1_test:-DCST_R1; do
    n=${t%%:*}
    gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 "${t#*:}" -I"$o/kstub" \
        "$k/modules/cst8xx_touch/touch_test.c" -o "$o/$n"
    "$o/$n" > "$o/$n.txt" || { grep FAIL "$o/$n.txt"; echo "kernel: $n failed" >&2; exit 1; }
    echo "kernel: $(tail -n 1 "$o/$n.txt")"
done
gcc -O2 -Wall -Wextra -Werror -I"$k/boards/r1/modules/codec_cs43131" -I"$k/modules/codec_rules" \
    "$k/boards/r1/modules/codec_cs43131/prep_test.c" -o "$o/prep_test"
"$o/prep_test" > "$o/prep_test.txt" || { grep FAIL "$o/prep_test.txt"; echo "kernel: prep_test failed" >&2; exit 1; }
echo "kernel: $(tail -n 1 "$o/prep_test.txt")"
if [[ $level == all ]]; then
    python3 "$k/kctl.py" --extra "Output Full Scale" /stock/module_driver/x1600_tempotec_v1_sound_card.ko /stock/module_driver/codec_cs43198_dual.ko -- \
        "$o/modules/x1600_tempotec_v1_sound_card.ko" "$o/modules/codec_cs43198_dual.ko"
fi
c=$o/cmp
rm -rf "$c"
mkdir -p "$c/out" "$c/boards/v1"
cp "$o/System.map" "$c/out/System.map-v1"
cp "$o/xImage.new" "$c/out/xImage-v1"
cp "$o/stock/stock.dtb" "$o/stock/stock.kallsyms" "$c/boards/v1/"
cp "$o/modules-need.txt" "$c/boards/v1/"
python3 "$k/tools/compare.py" --kit "$c" --tree "$src" --name v1 --model v1 > "$o/compare.txt"
grep -q 'not exported by the new kernel: 0$' "$o/compare.txt" || { echo "kernel: vendor imports missing" >&2; exit 1; }
if [[ $level == all ]]; then
    python3 "$k/dtcheck.py" "$o/xImage.new" "$o/stock.dts" > "$o/dtcheck.txt" ||
        { cat "$o/dtcheck.txt"; echo "kernel: device tree is not stock plus the ramoops node" >&2; exit 1; }
    cat "$o/dtcheck.txt"
    r=$o/r1
    rm -rf "$r" "$c/boards/r1"
    mkdir -p "$r" "$c/boards/r1"
    mv "$r1mods" "$r/modules"
    mv "$o/r1-firmware.new" "$r/firmware"
    mkdir -p "$r/test"
    for t in "$k"/boards/r1/test/*_test.c; do
        [[ -f $t ]] || continue
        n=$(basename "$t" .c)
        gcc -O2 -Wall -Wextra -Werror -Wno-unused-parameter -std=gnu99 -o "$r/test/$n" "$t" -lm
        "$r/test/$n" "$k/boards/r1/test/${n%_test}" > "$r/test/$n.log" 2>&1 ||
            { cat "$r/test/$n.log"; echo "kernel: r1 host test $n failed" >&2; exit 1; }
        echo "kernel: r1 host test $(tail -n 1 "$r/test/$n.log")"
    done
    python3 "$k/check.py" "$k" "$o" /stock-r1 "$o/System.map" all --table "$k/boards/r1/modules.tsv" --tag "$r" --values \
        --params "$k/boards/r1/params.tsv" |
        sed 's/^check:/check: r1:/' | tee "$r/check.txt"
    cp "$o/stock-r1/stock.dtb" "$o/stock-r1/stock.kallsyms" "$r/modules-need.txt" "$c/boards/r1/"
    dev_need=$(comm -13 <(mips-linux-gnu-nm -u "$r/modules/codec_cs43131.ko" | awk '{print $NF}' | sort -u) \
        <(mips-linux-gnu-nm -u "$r/modules/dev/codec_cs43131.ko" | awk '{print $NF}' | sort -u) | tr '\n' ' ')
    for s in $dev_need; do
        grep -q " __ksymtab_$s\$" "$o/stock-r1/stock.kallsyms" ||
            { echo "kernel: dev/codec_cs43131.ko imports $s, which the stock R1 kernel does not export" >&2; exit 1; }
    done
    echo "check: r1: dev/codec_cs43131.ko extra imports, all stock exports: ${dev_need:-none}"
    python3 "$k/tools/compare.py" --kit "$c" --tree "$src" --name v1 --model r1 > "$r/compare.txt"
    grep -q 'not exported by the new kernel: 0$' "$r/compare.txt" || { echo "kernel: R1 vendor imports missing" >&2; exit 1; }
    dtc -q -I dtb -O dts -o "$r/stock.dts" "$o/stock-r1/stock.dtb"
    sed -i 's/\\0/", "/g' "$r/stock.dts"
    python3 "$k/dtcheck.py" "$o/xImage.new" "$r/stock.dts" > "$r/dtcheck.txt" ||
        { cat "$r/dtcheck.txt"; echo "kernel: device tree is not the stock R1 one plus the ramoops node" >&2; exit 1; }
    sed 's/^check:/check: r1:/' "$r/dtcheck.txt"
    python3 "$k/kctl.py" --extra NOS_EN --extra DRE_EN --extra "Output Full Scale" /stock-r1/module_driver/x1600_hiby_r1_sound_card.ko /stock-r1/module_driver/codec_cs43131.ko -- \
        "$r/modules/x1600_hiby_r1_sound_card.ko" "$r/modules/codec_cs43131.ko" | sed 's/^check:/check: r1:/'
    ctl=$(strings -a "$r/modules/codec_cs43131.ko" | awk '$0 == "PATHS_SETTLED" {n++} END {print n + 0}')
    get=$(mips-linux-gnu-objdump -t "$r/modules/codec_cs43131.ko" |
        awk '$NF == "cs43131_settled_get" {n++} END {print n + 0}')
    [[ $ctl -ge 1 && $get -ge 1 ]] ||
        { echo "kernel: codec_cs43131.ko: PATHS_SETTLED $ctl, cs43131_settled_get $get" >&2; exit 1; }
    echo "check: r1: codec_cs43131.ko carries PATHS_SETTLED and cs43131_settled_get"
    python3 "$k/abi.py" check --kernel "$k" --out "$o" --sdk "$sdk/kernel/kernel-4.4.94" --tree "$src" --jobs "$jobs" \
        --need "$o/modules-need.txt" --need "$r/modules-need.txt"
    for t in $(cat "$k/boards/r1/abi-open.txt"); do
        grep -qx "$t" <<< "$(cut -f3 "$o/abi/headers.txt" | tr , '\n')" ||
            { echo "kernel: the R1 open modules pass $t to vendor modules, the ABI check does not list it" >&2; exit 1; }
    done
    echo "kernel: r1 open module types in the ABI check: $(paste -sd' ' "$k/boards/r1/abi-open.txt")"
else
    grep -q 'IDENTICAL to stock' "$o/compare.txt" || { echo "kernel: device tree differs from stock" >&2; exit 1; }
fi
mv "$o/xImage.new" "$o/xImage"
{
    echo "tree $hash"
    echo "level $level"
    echo "configs ${frags[*]}"
    echo "patches $stamp"
    echo "build $fresh"
    echo "uname $(sed -n 's/.*UTS_RELEASE "\(.*\)"/\1/p' include/generated/utsrelease.h) $(sed -n 's/.*UTS_VERSION "\(.*\)"/\1/p' include/generated/compile.h)"
    echo "xImage $(stat -c %s "$o/xImage") $(md5sum < "$o/xImage" | cut -c1-32)"
    echo "ktext $(md5sum < "$o/ktext.sum" | cut -c1-32)"
    echo "stock xImage $(cat "$o/stock/xImage.md5")"
    echo "$(tail -n 1 "$o/period_test.txt" | sed 's/^period_test: /period_test /')"
    echo "$(tail -n 1 "$o/rates_test.txt" | sed 's/^rates_test: /rates_test /')"
    echo "$(tail -n 1 "$o/trim_test.txt" | sed 's/^trim_test: /trim_test /')"
    echo "$(tail -n 1 "$o/switch_test.txt" | sed 's/^switch_test: /switch_test /')"
    echo "$(tail -n 1 "$o/keys_test.txt" | sed 's/^keys_test: /keys_test /')"
    echo "$(tail -n 1 "$o/keys_plain_test.txt" | sed 's/^keys_plain_test: /keys_plain_test /')"
    echo "$(tail -n 1 "$o/led_test.txt" | sed 's/^led_test: /led_test /')"
    echo "$(tail -n 1 "$o/gauge_test.txt" | sed 's/^gauge_test: /gauge_test /')"
    echo "$(tail -n 1 "$o/touch_test.txt" | sed 's/^touch_test: /touch_test /')"
    echo "$(tail -n 1 "$o/touch_r1_test.txt" | sed 's/^touch_r1_test: /touch_r1_test /')"
    echo "$(tail -n 1 "$o/prep_test.txt" | sed 's/^prep_test: /prep_test /')"
    [[ $level != all ]] || sed -n 's/^check: //p' "$o/dtcheck.txt"
    for m in "$o"/modules/*.ko; do
        [[ -f $m ]] && echo "module $(basename "$m") $(md5sum < "$m" | cut -c1-32)"
    done
    [[ $level != all ]] || echo "dev codec_cs43198_dual.ko $(md5sum < "$o/modules/dev/codec_cs43198_dual.ko" | cut -c1-32)"
} > "$o/report.txt"
if [[ $level == all ]]; then
    {
        echo "tree $hash"
        echo "stock xImage $(cat "$o/stock-r1/xImage.md5")"
        echo "kcmp $(tail -n 1 "$o/stock-r1/kcmp.txt" | sed 's/^kcmp: //')"
        sed -n 's/^check: r1: \([0-9]* vendor modules import .*\)/imports \1/p' "$r/check.txt"
        sed -n 's/^check: r1: set \(.*\)/set \1/p' "$r/check.txt"
        sed -n 's/^check: //p' "$r/dtcheck.txt"
        sed 's/^/abi /' "$o/abi/report.txt"
        for t in "$r"/test/*_test.log; do
            [[ -f $t ]] && echo "test $(tail -n 1 "$t")"
        done
        echo "soc_aic $aicdrain"
        for m in "$r"/modules/*.ko; do
            [[ -f $m ]] && echo "module $(basename "$m") $(md5sum < "$m" | cut -c1-32)"
        done
        echo "dev codec_cs43131.ko $(md5sum < "$r/modules/dev/codec_cs43131.ko" | cut -c1-32)"
        for m in "$r"/firmware/*/*; do
            [[ -f $m ]] && echo "firmware ${m#"$r"/firmware/} $(md5sum < "$m" | cut -c1-32)"
        done
    } > "$r/report.txt"
fi
echo "kernel: ok"
