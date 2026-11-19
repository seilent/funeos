#!/usr/bin/env bash
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
init=$here/rootfs/etc/init.d
r1init=$here/boards/r1/rootfs/etc/init.d
r1mod=$here/boards/r1/rootfs/module_driver
data=$repo/build/rootfs/etc/init.d/S35_funeos_data
bbdir=$(BOARD=v1 "$repo/build/pkg/busybox.sh") || exit 1

stub() {
    local name=$1 body=$2
    printf '#!/bin/sh\necho "%s $*" >> "$FUNEOS_ROOT/ev/calls"\n%s\n' "$name" "$body" > "$root/stub/$name"
    chmod 755 "$root/stub/$name"
}

mkroot() {
    root=$base/$1
    rm -rf "$root"
    mkdir -p "$root"/{stub,ev,tmp/funeos,proc,dev,etc,usr/data,module_driver,sys/class/ubi,sys/block/zram0,proc/sys/vm}
    mkdir -p "$root"/sys/devices/system/cpu/cpu0/cpufreq "$root"/sys/devices/system/cpu/cpufreq/ondemand
    printf 'dev:    size   erasesize  name\nmtd5: 00080000 00020000 "ota"\nmtd6: 02d00000 00020000 "userdata"\n' > "$root/proc/mtd"
    : > "$root/proc/mounts"
    : > "$root/dev/mtd6"
    : > "$root/dev/ubi_ctrl"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets base\n' > "$root/etc/funeos-kernel"
    : > "$root/ev/calls"
    mkdir -p "$root/etc/init.d"
    cp "$init"/* "$data" "$root/etc/init.d/"
    ln -s usr/data "$root/data"
    : > "$root/module_driver/v1_cpufreq.ko"
    stub ubiattach 'mkdir -p "$FUNEOS_ROOT/sys/class/ubi/ubi1"; : > "$FUNEOS_ROOT/dev/ubi1_0"'
    stub mount 'echo "$5 $6 ubifs rw,sync 0 0" >> "$FUNEOS_ROOT/proc/mounts"'
    stub flash_erase 'exit 0'
    stub ubimkvol 'exit 0'
    stub mount_ubifs.sh 'exit 0'
    stub insmod 'exit 0'
    stub mkswap 'exit 0'
    stub swapon 'exit 0'
    stub pidof 'exit 0'
    stub sleep 'exit 0'
}

run() {
    env -i HOME=/ FUNEOS_ROOT="$root" PATH="$root/stub:$bbdir" "$bbdir/busybox" sh "$@"
}

state() { grep "^$1 " "$root/tmp/funeos-kernel-state" 2> /dev/null | cut -d' ' -f2-; }
kboot() { cat "$root/usr/data/funeos/kboot" 2> /dev/null || echo missing; }
called() { grep -q "^$1" "$root/ev/calls"; }
kmsg() { grep -q "$1" "$root/dev/kmsg" 2> /dev/null; }
s21() {
    run "$init/S21mount_ubifs" start
    rc=$?
}
expect() {
    local what=$1
    shift
    "$@" || fails+=("$what")
}
eq() { [[ $1 == "$2" ]]; }
newboot() { rm -f "$root/tmp/funeos/funeos-data-done"; }
boot() {
    newboot
    run "$init/S10z_funeos_boot" start
    rc=$?
}

finish() {
    if ((${#fails[@]})); then
        printf 'FAIL %s: %s\n' "$1" "$(IFS=';'; echo "${fails[*]}")" > "$base/results/$1"
    else
        echo "PASS $1" > "$base/results/$1"
    fi
}

t_first_boot() {
    mkroot first_boot
    boot
    expect "exit 0" eq "$rc" 0
    expect "attach userdata as ubi1" called "ubiattach -m 6 -d 1"
    expect "mount sync ubifs" called "mount -o sync -t ubifs $root/dev/ubi1_0 $root/usr/data"
    expect "kboot 1" eq "$(kboot)" 1
    expect "state kboot 0" eq "$(state kboot)" 0
    expect "data mounted" eq "$(state data)" mounted
    expect "open set" eq "$(state vendor)" no
    expect "zram on" eq "$(state zram)" yes
    expect "cpufreq on" eq "$(state cpufreq)" yes
    expect "kernel id" eq "$(state tree)" abc123
    expect "sets" eq "$(state sets)" base
    expect "no erase" eval '! called flash_erase'
    finish first_boot
}

t_counter() {
    local k want
    mkroot counter
    for k in 0 1 2 5; do
        mkdir -p "$root/usr/data/funeos"
        echo $k > "$root/usr/data/funeos/kboot"
        : > "$root/proc/mounts"
        boot
        want=no
        ((k >= 2)) && want=yes
        expect "kboot $k bumps" eq "$(kboot)" $((k + 1))
        expect "kboot $k vendor $want" eq "$(state vendor)" $want
        expect "kboot $k zram" eq "$(state zram)" "$([[ $want == yes ]] && echo no || echo yes)"
        expect "kboot $k cpufreq" eq "$(state cpufreq)" "$([[ $want == yes ]] && echo no || echo yes)"
    done
    echo garbage > "$root/usr/data/funeos/kboot"
    boot
    expect "garbage reads 0" eq "$(state kboot)" 0
    expect "garbage bumps to 1" eq "$(kboot)" 1
    finish counter
}

t_flags() {
    local f
    mkroot flags
    mkdir -p "$root/usr/data/funeos/dev"
    for f in kvendor nozram nocpufreq; do
        rm -f "$root"/usr/data/funeos/dev/* "$root/usr/data/funeos/kboot"
        : > "$root/usr/data/funeos/dev/$f"
        : > "$root/proc/mounts"
        boot
        expect "$f vendor" eq "$(state vendor)" "$([[ $f == kvendor ]] && echo yes || echo no)"
        expect "$f zram" eq "$(state zram)" "$([[ $f == nozram ]] && echo no || echo yes)"
        expect "$f cpufreq" eq "$(state cpufreq)" "$([[ $f == nocpufreq ]] && echo no || echo yes)"
    done
    finish flags
}

t_attach_fails() {
    mkroot attach_fails
    stub ubiattach 'exit 1'
    boot
    expect "exit 0" eq "$rc" 0
    expect "data failed" eq "$(state data)" failed
    expect "tripped vendor" eq "$(state vendor)" yes
    expect "tripped zram" eq "$(state zram)" no
    expect "tripped cpufreq" eq "$(state cpufreq)" no
    expect "not mounted" eq "$(cat "$root/proc/mounts")" ""
    expect "no mount call" eval '! called mount'
    expect "no erase" eval '! called flash_erase'
    expect "no kboot" eq "$(kboot)" missing
    finish attach_fails
}

t_mount_fails() {
    mkroot mount_fails
    stub mount 'exit 255'
    boot
    expect "exit 0" eq "$rc" 0
    expect "data failed" eq "$(state data)" failed
    expect "tripped" eq "$(state vendor)" yes
    expect "no erase" eval '! called flash_erase'
    finish mount_fails
}

t_no_nodes() {
    mkroot no_nodes
    rm -f "$root/dev/mtd6" "$root/stub/sleep"
    SECONDS=0
    boot
    expect "exit 0" eq "$rc" 0
    expect "data failed" eq "$(state data)" failed
    expect "no attach" eval '! called ubiattach'
    expect "bounded" eval '((SECONDS < 10))'
    rm -f "$root/proc/mtd"
    : > "$root/proc/mtd"
    boot
    expect "no userdata partition" eq "$(state data)" failed
    finish no_nodes
}

t_already_mounted() {
    mkroot already_mounted
    echo "$root/dev/ubi1_0 $root/usr/data ubifs rw,sync 0 0" > "$root/proc/mounts"
    mkdir -p "$root/sys/class/ubi/ubi1" "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kboot"
    boot
    expect "no attach" eval '! called ubiattach'
    expect "no mount" eval '! called mount'
    expect "mounted" eq "$(state data)" mounted
    expect "kboot 2" eq "$(kboot)" 2
    finish already_mounted
}

t_s21() {
    mkroot s21
    echo "/dev/ubi1_0 /usr/data ubifs rw,sync 0 0" > "$root/proc/mounts"
    s21
    expect "exit 0 mounted" eq "$rc" 0
    expect "skips when mounted" eval '! called mount_ubifs.sh'
    : > "$root/proc/mounts"
    rm -f "$root/etc/funeos-kernel"
    s21
    expect "exit 0 stock image" eq "$rc" 0
    expect "stock path on a stock image" called "mount_ubifs.sh userdata /usr/data/"
    finish s21
}

t_s21_no_state() {
    mkroot s21_no_state
    stub ubiattach 'exit 1'
    rm -f "$root/tmp/funeos-kernel-state"
    s21
    expect "exit 0" eq "$rc" 0
    expect "retried the attach" called "ubiattach -m 6 -d 1"
    expect "no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
    expect "no erase" eval '! called flash_erase'
    expect "unmounted" eq "$(cat "$root/proc/mounts")" ""
    expect "logged" kmsg "left unmounted, no erase"
    finish s21_no_state
}

t_base_absent() {
    mkroot base_absent
    rm -f "$root/module_driver/v1_cpufreq.ko" "$root/etc/init.d/S22_funeos_zram"
    boot
    expect "mounted" eq "$(state data)" mounted
    expect "open set" eq "$(state vendor)" no
    expect "no zram without S22" eq "$(state zram)" no
    expect "no cpufreq without the module" eq "$(state cpufreq)" no
    expect "kboot counts" eq "$(kboot)" 1
    finish base_absent
}

t_s21_attach_fails() {
    mkroot s21_attach_fails
    stub ubiattach 'exit 1'
    boot
    s21
    expect "exit 0" eq "$rc" 0
    expect "retried the attach" eq "$(grep -c '^ubiattach' "$root/ev/calls")" 2
    expect "no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
    expect "no erase" eval '! called flash_erase'
    expect "no ubimkvol" eval '! called ubimkvol'
    expect "unmounted" eq "$(cat "$root/proc/mounts")" ""
    expect "state data failed" eq "$(state data)" failed
    expect "logged" kmsg "left unmounted, no erase"
    finish s21_attach_fails
}

t_s21_mount_fails() {
    mkroot s21_mount_fails
    stub mount 'exit 255'
    boot
    s21
    expect "exit 0" eq "$rc" 0
    expect "retried the mount" eq "$(grep -c '^mount ' "$root/ev/calls")" 2
    expect "no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
    expect "no erase" eval '! called flash_erase'
    expect "state data failed" eq "$(state data)" failed
    expect "logged" kmsg "left unmounted, no erase"
    finish s21_mount_fails
}

t_s21_retry_mounts() {
    mkroot s21_retry_mounts
    stub ubiattach 'mkdir -p "$FUNEOS_ROOT/sys/class/ubi/ubi1"'
    boot
    expect "first try failed" eq "$(state data)" failed
    : > "$root/dev/ubi1_0"
    s21
    expect "exit 0" eq "$rc" 0
    expect "mounted on the retry" eq "$(cut -d' ' -f2 "$root/proc/mounts")" "$root/usr/data"
    expect "state data late" eq "$(state data)" late
    expect "still tripped" eq "$(state vendor)" yes
    expect "no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
    expect "no erase" eval '! called flash_erase'
    expect "logged" kmsg "mounted on the retry"
    finish s21_retry_mounts
}

booted() {
    : > "$root/tmp/funeos/funeos.booted"
    printf '5.00\nsoc_aic.sh 0\ncywdhd.sh 0\nmac 0\n' > "$root/tmp/funeos/funeos.late"
}

waited() {
    local n
    for n in $(seq 1 100); do
        [[ $(kboot) == "$1" ]] && return 0
        /bin/sleep 0.05
    done
    return 1
}

t_s13() {
    local c=sys/devices/system/cpu/cpu0/cpufreq g=sys/devices/system/cpu/cpufreq/ondemand
    mkroot s13
    boot
    echo performance > "$root/$c/scaling_governor"
    booted
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "loads v1_cpufreq" called "insmod $root/module_driver/v1_cpufreq.ko"
    expect "kboot 0 after funeos ran and the late stage ended" waited 0
    finish s13
}

t_s13_fallback() {
    local c=sys/devices/system/cpu/cpu0/cpufreq g=sys/devices/system/cpu/cpufreq/ondemand
    mkroot s13_fallback
    boot
    echo performance > "$root/$c/scaling_governor"
    : > "$root/tmp/funeos/funeos.booted"
    run "$init/S13_funeos_cpufreq" wait
    expect "exit 0" eq "$?" 0
    expect "ondemand from the waiter with no funeos.late" eq "$(cat "$root/$c/scaling_governor")" ondemand
    expect "sampling_rate" eq "$(cat "$root/$g/sampling_rate" 2> /dev/null)" 100000
    expect "up_threshold" eq "$(cat "$root/$g/up_threshold" 2> /dev/null)" 80
    expect "no funeos.late: kboot kept" eq "$(kboot)" 1
    finish s13_fallback
}

t_s13_sets() {
    local rows
    mkroot s13_sets
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets base aic audio-core fb\nscript soc_aic.sh\nscript codec_cs43198_dual.sh\nscript soc_fb.sh\n' > "$root/etc/funeos-kernel"
    mkdir -p "$root/etc/funeos"
    printf 'boot soc_fb.sh\nlate soc_aic.sh audio\nlate codec_cs43198_dual.sh audio\nlate cywdhd.sh radio\n' > "$root/etc/funeos/modules.order"
    for rows in "soc_aic.sh 1;codec_cs43198_dual.sh 0=1" "soc_aic.sh 0;codec_cs43198_dual.sh 124=1" \
        "soc_aic.sh 0;codec_cs43198_dual.sh 0;cywdhd.sh 124=0" "soc_aic.sh 0;cywdhd.sh 0=1" \
        "soc_aic.sh 124;codec_cs43198_dual.sh 0;soc_aic.sh-end 0=1" "=1"; do
        rm -f "$root/usr/data/funeos/kboot"
        : > "$root/proc/mounts"
        boot
        : > "$root/tmp/funeos/funeos.booted"
        { echo 5.00; tr ';' '\n' <<< "${rows%=*}"; } > "$root/tmp/funeos/funeos.late"
        run "$init/S13_funeos_cpufreq" wait
        expect "${rows%=*}: kboot ${rows#*=}" eq "$(kboot)" "${rows#*=}"
    done
    finish s13_sets
}

t_s13_late() {
    local c=sys/devices/system/cpu/cpu0/cpufreq g=sys/devices/system/cpu/cpufreq/ondemand
    mkroot s13_late
    boot
    echo performance > "$root/$c/scaling_governor"
    booted
    echo 5.00 > "$root/tmp/funeos/funeos.late"
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "kboot 0 after funeos ran" waited 0
    expect "the waiter leaves the governor to the late stage" eq "$(cat "$root/$c/scaling_governor")" performance
    run "$init/S13_funeos_cpufreq" governor
    expect "governor exit 0" eq "$?" 0
    expect "ondemand from the governor action" eq "$(cat "$root/$c/scaling_governor")" ondemand
    expect "sampling_rate" eq "$(cat "$root/$g/sampling_rate" 2> /dev/null)" 100000
    expect "up_threshold" eq "$(cat "$root/$g/up_threshold" 2> /dev/null)" 80
    echo performance > "$root/$c/scaling_governor"
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nocpufreq"
    boot
    run "$init/S13_funeos_cpufreq" governor
    expect "nocpufreq: the governor action leaves it" eq "$(cat "$root/$c/scaling_governor")" performance
    finish s13_late
}

t_s13_tripped() {
    mkroot s13_tripped
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/kboot"
    boot
    booted
    run "$init/S13_funeos_cpufreq" wait
    expect "exit 0" eq "$?" 0
    expect "no insmod on a tripped boot" eval '! called insmod'
    expect "kboot kept at 3" eq "$(kboot)" 3
    finish s13_tripped
}

t_s13_off() {
    local c=sys/devices/system/cpu/cpu0/cpufreq
    mkroot s13_off
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nocpufreq"
    boot
    echo performance > "$root/$c/scaling_governor"
    booted
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "no insmod" eval '! called insmod'
    expect "kboot still cleared" waited 0
    expect "governor untouched" eq "$(cat "$root/$c/scaling_governor")" performance
    finish s13_off
}

t_s13_no_funeos() {
    mkroot s13_no_funeos
    stub pidof 'exit 1'
    boot
    booted
    run "$init/S13_funeos_cpufreq" wait
    expect "exit 0" eq "$?" 0
    expect "kboot kept" eq "$(kboot)" 1
    rm -f "$root/tmp/funeos/funeos.booted"
    stub pidof 'exit 0'
    run "$init/S13_funeos_cpufreq" wait
    expect "never booted, kboot kept" eq "$(kboot)" 1
    rm -f "$root/tmp/funeos-kernel-state"
    run "$init/S13_funeos_cpufreq" start
    expect "no state exit 0" eq "$?" 0
    expect "no state no insmod" eval '! called insmod'
    finish s13_no_funeos
}

t_s22() {
    local z=sys/block/zram0 v=proc/sys/vm
    mkroot s22
    boot
    : > "$root/$z/disksize"
    : > "$root/dev/zram0"
    run "$init/S22_funeos_zram" start
    expect "exit 0" eq "$?" 0
    expect "lz4" eq "$(cat "$root/$z/comp_algorithm")" lz4
    expect "10 MB" eq "$(cat "$root/$z/disksize")" 10485760
    expect "mem_limit 8 MB" eq "$(cat "$root/$z/mem_limit")" 8388608
    expect "disk fits the limit" eval '[ "$(cat "$root/$z/disksize")" -le $(( $(cat "$root/$z/mem_limit") * 5 / 4 )) ]'
    expect "page-cluster 0" eq "$(cat "$root/$v/page-cluster")" 0
    expect "min_free_kbytes 2048" eq "$(cat "$root/$v/min_free_kbytes")" 2048
    expect "swappiness 100" eq "$(cat "$root/$v/swappiness")" 100
    expect "mkswap" called "mkswap $root/dev/zram0"
    expect "swapon" called "swapon $root/dev/zram0"
    finish s22
}

t_s22_off() {
    mkroot s22_off
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nozram"
    boot
    : > "$root/sys/block/zram0/disksize"
    run "$init/S22_funeos_zram" start
    expect "exit 0" eq "$?" 0
    expect "disksize untouched" eq "$(cat "$root/sys/block/zram0/disksize")" ""
    expect "no swapon" eval '! called swapon'
    rm -f "$root/tmp/funeos-kernel-state"
    run "$init/S22_funeos_zram" start
    expect "no state exit 0" eq "$?" 0
    finish s22_off
}

mscroot() {
    mkroot "$1"
    mkdir -p "$root/module_driver/vendor" "$root/sys/devices/platform/md_ingenic,mmc.1" "$root/sys/block"
    : > "$root/module_driver/soc_msc.ko"
    : > "$root/module_driver/vendor/soc_msc.ko"
    echo Y > "$root/sys/devices/platform/md_ingenic,mmc.1/present"
}
mscfail() { cat "$root/usr/data/funeos/mscfail" 2> /dev/null || echo missing; }
setfail() { mkdir -p "$root/usr/data/funeos" && echo "$1" > "$root/usr/data/funeos/mscfail"; }
present() { echo "$1" > "$root/sys/devices/platform/md_ingenic,mmc.1/present"; }
disk() { mkdir -p "$root/sys/block/mmcblk0"; }
again() {
    rm -f "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
}
s14() {
    run "$init/S14_funeos_msc" "${1:-wait}"
    rc=$?
}

t_msc_first_boot() {
    mscroot msc_first_boot
    boot
    expect "exit 0" eq "$rc" 0
    expect "msc yes" eq "$(state msc)" yes
    expect "open set" eq "$(state vendor)" no
    expect "zram on" eq "$(state zram)" yes
    expect "no mscfail written" eq "$(mscfail)" missing
    finish msc_first_boot
}

t_msc_flag() {
    mscroot msc_flag
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nomsc"
    boot
    expect "nomsc msc no" eq "$(state msc)" no
    expect "nomsc open set" eq "$(state vendor)" no
    expect "nomsc zram" eq "$(state zram)" yes
    expect "nomsc cpufreq" eq "$(state cpufreq)" yes
    rm -f "$root/usr/data/funeos/dev/nomsc"
    again
    expect "flag removed msc yes" eq "$(state msc)" yes
    finish msc_flag
}

t_msc_tripped() {
    mscroot msc_tripped
    setfail 0
    echo 2 > "$root/usr/data/funeos/kboot"
    boot
    expect "tripped vendor" eq "$(state vendor)" yes
    expect "tripped msc no" eq "$(state msc)" no
    mkroot msc_tripped
    : > "$root/module_driver/soc_msc.ko"
    mkdir -p "$root/module_driver/vendor"
    : > "$root/module_driver/vendor/soc_msc.ko"
    stub ubiattach 'exit 1'
    boot
    expect "data failed msc no" eq "$(state msc)" no
    finish msc_tripped
}

t_msc_absent() {
    mkroot msc_absent
    boot
    expect "no module msc no" eq "$(state msc)" no
    : > "$root/module_driver/soc_msc.ko"
    again
    expect "stock module only msc no" eq "$(state msc)" no
    rm -f "$root/module_driver/soc_msc.ko"
    mkdir -p "$root/module_driver/vendor"
    : > "$root/module_driver/vendor/soc_msc.ko"
    again
    expect "vendor copy only msc no" eq "$(state msc)" no
    finish msc_absent
}

t_msc_kvendor() {
    mscroot msc_kvendor
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/kvendor"
    boot
    expect "kvendor vendor" eq "$(state vendor)" yes
    expect "kvendor msc no" eq "$(state msc)" no
    finish msc_kvendor
}

t_msc_strikes() {
    local k want
    mscroot msc_strikes
    for k in 0 1 2 5 garbage; do
        setfail $k
        rm -f "$root/usr/data/funeos/kboot"
        : > "$root/proc/mounts"
        boot
        want=yes
        [[ $k == 2 || $k == 5 ]] && want=no
        expect "mscfail $k msc $want" eq "$(state msc)" $want
        expect "mscfail $k open set" eq "$(state vendor)" no
        expect "mscfail $k zram" eq "$(state zram)" yes
        expect "mscfail $k cpufreq" eq "$(state cpufreq)" yes
        expect "mscfail $k kept" eq "$(mscfail)" $k
    done
    finish msc_strikes
}

t_msc_wait_seen() {
    mscroot msc_wait_seen
    setfail 1
    boot
    disk
    : > "$root/ev/calls"
    s14
    expect "exit 0" eq "$rc" 0
    expect "seen clears" eq "$(mscfail)" 0
    expect "no kmsg" test ! -e "$root/dev/kmsg"
    expect "no wait with the disk" eval '! called sleep'
    rm -f "$root/usr/data/funeos/mscfail"
    s14
    expect "seen writes 0" eq "$(mscfail)" 0
    finish msc_wait_seen
}

t_msc_wait_missing() {
    mscroot msc_wait_missing
    boot
    : > "$root/ev/calls"
    s14
    expect "exit 0" eq "$rc" 0
    expect "first strike" eq "$(mscfail)" 1
    expect "waited 30 s" eq "$(grep -c '^sleep' "$root/ev/calls")" 30
    expect "logged" kmsg "no mmcblk0 in 30 s, mscfail 1"
    again
    expect "one strike msc yes" eq "$(state msc)" yes
    s14
    expect "second strike" eq "$(mscfail)" 2
    again
    expect "two strikes msc no" eq "$(state msc)" no
    expect "two strikes open set" eq "$(state vendor)" no
    rm -f "$root/sys/devices/platform/md_ingenic,mmc.1/present"
    setfail 0
    again
    s14
    expect "no host counts" eq "$(mscfail)" 1
    finish msc_wait_missing
}

t_msc_wait_nocard() {
    mscroot msc_wait_nocard
    setfail 1
    present N
    boot
    s14
    expect "exit 0" eq "$rc" 0
    expect "no card keeps" eq "$(mscfail)" 1
    expect "no kmsg" test ! -e "$root/dev/kmsg"
    : > "$root/ev/calls"
    stub sleep 'echo N > "$FUNEOS_ROOT/sys/devices/platform/md_ingenic,mmc.1/present"'
    present Y
    s14
    expect "pulled while waiting keeps" eq "$(mscfail)" 1
    expect "stopped at the pull" eq "$(grep -c '^sleep' "$root/ev/calls")" 1
    finish msc_wait_nocard
}

t_msc_vendor_dead_card() {
    mscroot msc_vendor_dead_card
    setfail 2
    boot
    expect "struck off" eq "$(state msc)" no
    s14
    expect "exit 0" eq "$rc" 0
    expect "dead on vendor clears" eq "$(mscfail)" 0
    expect "no kmsg" test ! -e "$root/dev/kmsg"
    again
    expect "back on" eq "$(state msc)" yes
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nomsc"
    setfail 1
    disk
    again
    s14
    expect "vendor boot with a disk keeps" eq "$(mscfail)" 1
    present N
    rm -rf "$root/sys/block/mmcblk0"
    s14
    expect "vendor boot no card keeps" eq "$(mscfail)" 1
    finish msc_vendor_dead_card
}

t_msc_start() {
    mscroot msc_start
    boot
    disk
    s14 start
    expect "exit 0" eq "$rc" 0
    expect "background waiter clears" waitfail 0
    rm -f "$root/tmp/funeos-kernel-state" "$root/usr/data/funeos/mscfail"
    s14 start
    expect "no state exit 0" eq "$rc" 0
    /bin/sleep 0.3
    expect "no state no waiter" eq "$(mscfail)" missing
    finish msc_start
}

t_msc_load() {
    local sh=$here/rootfs/module_driver/soc_msc.sh
    mscroot msc_load
    sed "s|/tmp/funeos-kernel-state|$root/tmp/funeos-kernel-state|" "$sh" > "$root/module_driver/soc_msc.sh"
    loaded() {
        : > "$root/ev/calls"
        (cd "$root/module_driver" && run soc_msc.sh)
        grep '^insmod ' "$root/ev/calls" | cut -d' ' -f2
    }
    boot
    expect "msc yes loads the open module" eq "$(loaded)" ./soc_msc.ko
    expect "stock params" called "insmod ./soc_msc.ko wifi_power_on=-1"
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nomsc"
    again
    expect "nomsc state" eq "$(state msc)" no
    expect "nomsc loads vendor" eq "$(loaded)" vendor/soc_msc.ko
    rm -f "$root/usr/data/funeos/dev/nomsc"
    : > "$root/usr/data/funeos/dev/kvendor"
    again
    expect "kvendor loads vendor" eq "$(loaded)" vendor/soc_msc.ko
    rm -f "$root/tmp/funeos-kernel-state"
    expect "no state loads vendor" eq "$(loaded)" vendor/soc_msc.ko
    echo 'msc yes ' > "$root/tmp/funeos-kernel-state"
    expect "only the exact line opens" eq "$(loaded)" vendor/soc_msc.ko
    printf 'vendor no\nmsc yes\n' > "$root/tmp/funeos-kernel-state"
    expect "written msc yes loads the open module" eq "$(loaded)" ./soc_msc.ko
    printf 'vendor no\nmsc no\n' > "$root/tmp/funeos-kernel-state"
    expect "written msc no loads vendor" eq "$(loaded)" vendor/soc_msc.ko
    printf 'vendor yes\n' > "$root/tmp/funeos-kernel-state"
    expect "written vendor yes loads vendor" eq "$(loaded)" vendor/soc_msc.ko
    finish msc_load
}

waitfail() {
    local n
    for n in $(seq 1 100); do
        [[ $(mscfail) == "$1" ]] && return 0
        /bin/sleep 0.05
    done
    return 1
}

olddir() {
    mkdir -p "$root/usr/data/flatdap/eq" "$root/usr/data/flatdap/bt/lib/bluetooth"
    echo "$1" > "$root/usr/data/flatdap/kboot"
    echo 'volume=60' > "$root/usr/data/flatdap/settings.ini"
    echo '{"track":4}' > "$root/usr/data/flatdap/state.json"
    echo 'preamp -3' > "$root/usr/data/flatdap/eq/HD 650.txt"
    echo '[General]' > "$root/usr/data/flatdap/bt/lib/bluetooth/settings"
}
sums() { (cd "$1" 2> /dev/null && find . -type f ! -name kboot ! -name .funeos-dir -exec md5sum {} + | LC_ALL=C sort -k2); }
nolink() { [[ ! -e $root/usr/data/flatdap && ! -L $root/usr/data/flatdap ]]; }
marked() { [[ -f $root/usr/data/funeos/.funeos-dir ]]; }
s35() {
    run "$root/etc/init.d/S35_funeos_data" start
    rc=$?
}

t_data_move() {
    local want
    mkroot data_move
    olddir 1
    want=$(sums "$root/usr/data/flatdap")
    boot
    expect "exit 0" eq "$rc" 0
    expect "moved before kboot, kboot 2" eq "$(kboot)" 2
    expect "state kboot 1" eq "$(state kboot)" 1
    expect "open set" eq "$(state vendor)" no
    expect "files kept" eq "$(sums "$root/usr/data/funeos")" "$want"
    expect "marker" marked
    expect "no /data/flatdap left" nolink
    expect "no kmsg" test ! -e "$root/dev/kmsg"
    boot
    expect "second boot kboot 3" eq "$(kboot)" 3
    expect "second boot no /data/flatdap" nolink
    expect "second boot no stray" test ! -e "$root/usr/data/funeos.stray.1"
    finish data_move
}

t_data_late() {
    local want
    mkroot data_late
    stub ubiattach 'mkdir -p "$FUNEOS_ROOT/sys/class/ubi/ubi1"'
    olddir 0
    want=$(sums "$root/usr/data/flatdap")
    boot
    expect "first try failed" eq "$(state data)" failed
    expect "not moved while unmounted" test -d "$root/usr/data/flatdap" -a ! -L "$root/usr/data/flatdap"
    expect "no new dir" test ! -e "$root/usr/data/funeos"
    : > "$root/dev/ubi1_0"
    s21
    expect "exit 0" eq "$rc" 0
    expect "state data late" eq "$(state data)" late
    expect "moved on the retry" eq "$(sums "$root/usr/data/funeos")" "$want"
    expect "kboot carried" eq "$(kboot)" 0
    expect "no /data/flatdap left" nolink
    finish data_late
}

t_data_slip() {
    local want
    mkroot data_slip
    olddir 1
    want=$(sums "$root/usr/data/flatdap")
    mv "$root/etc/init.d/S35_funeos_data" "$root/S35"
    boot
    expect "slip: stray kboot 1" eq "$(kboot)" 1
    echo '{"track":1}' > "$root/usr/data/funeos/state.json"
    echo 'volume=0' > "$root/usr/data/funeos/settings.ini"
    mv "$root/S35" "$root/etc/init.d/S35_funeos_data"
    s35
    expect "exit 0" eq "$rc" 0
    expect "the old dir wins" eq "$(sums "$root/usr/data/funeos")" "$want"
    expect "old kboot" eq "$(kboot)" 1
    expect "stray kept aside" eq "$(cat "$root/usr/data/funeos.stray.1/settings.ini" 2> /dev/null)" volume=0
    expect "marker" marked
    expect "no /data/flatdap left" nolink
    expect "logged" kmsg "moved to /data/funeos.stray.1"
    finish data_slip
}

t_data_wayback() {
    local want old
    mkroot data_wayback
    olddir 0
    boot
    mkdir -p "$root/usr/data/flatdap"
    echo 'volume=10' > "$root/usr/data/flatdap/settings.ini"
    want=$(sums "$root/usr/data/funeos")
    old=$(sums "$root/usr/data/flatdap")
    boot
    expect "exit 0" eq "$rc" 0
    expect "new dir kept" eq "$(sums "$root/usr/data/funeos")" "$want"
    expect "old dir untouched" eq "$(sums "$root/usr/data/flatdap")" "$old"
    expect "no stray" test ! -e "$root/usr/data/funeos.stray.1"
    expect "logged" kmsg "both present, /data/funeos kept"
    rm -f "$root/dev/kmsg"
    s35
    expect "the slot run after S10z does nothing" test ! -e "$root/dev/kmsg"
    newboot
    s35
    expect "logged every boot" kmsg "both present, /data/funeos kept"
    finish data_wayback
}

t_data_cut() {
    mkroot data_cut
    olddir 0
    boot
    ln -s funeos "$root/usr/data/flatdap"
    boot
    expect "the link an older image made is removed" nolink
    expect "files kept" eq "$(cat "$root/usr/data/funeos/settings.ini")" volume=60
    rm -f "$root/usr/data/funeos/.funeos-dir"
    newboot
    s35
    expect "cut before the marker: marker" marked
    expect "cut before the marker: no link made" nolink
    finish data_cut
}

t_data_readonly() {
    local want
    mkroot data_readonly
    olddir 1
    want=$(sums "$root/usr/data/flatdap")
    chmod 555 "$root/usr/data"
    boot
    chmod 755 "$root/usr/data"
    expect "exit 0" eq "$rc" 0
    expect "nothing moved" eq "$(sums "$root/usr/data/flatdap")" "$want"
    expect "no new dir" test ! -e "$root/usr/data/funeos"
    expect "mounted" eq "$(state data)" mounted
    boot
    expect "moved on the next boot" eq "$(sums "$root/usr/data/funeos")" "$want"
    finish data_readonly
}

t_data_notdir() {
    local want
    mkroot data_notdir
    olddir 0
    want=$(sums "$root/usr/data/flatdap")
    ln -s gone "$root/usr/data/funeos"
    boot
    expect "dangling: exit 0" eq "$rc" 0
    expect "dangling: not moved into the link" eq "$(sums "$root/usr/data/flatdap")" "$want"
    expect "dangling: link left" eq "$(readlink "$root/usr/data/funeos")" gone
    expect "dangling: logged" kmsg "not a directory"
    rm -f "$root/usr/data/funeos" "$root/dev/kmsg"
    mkdir "$root/usr/data/other"
    ln -s other "$root/usr/data/funeos"
    newboot
    s35
    expect "live link: exit 0" eq "$rc" 0
    expect "live link: old dir unchanged" eq "$(sums "$root/usr/data/flatdap")" "$want"
    expect "live link: target stays empty" eq "$(ls -A "$root/usr/data/other")" ""
    expect "live link: logged" kmsg "not a directory"
    rm -f "$root/usr/data/funeos" "$root/dev/kmsg"
    echo x > "$root/usr/data/funeos"
    newboot
    s35
    expect "file: exit 0" eq "$rc" 0
    expect "file: old dir unchanged" eq "$(sums "$root/usr/data/flatdap")" "$want"
    expect "file: kept" eq "$(cat "$root/usr/data/funeos")" x
    expect "file: logged" kmsg "not a directory"
    finish data_notdir
}

t_data_marker_fails() {
    mkroot data_marker_fails
    boot
    chmod 555 "$root/usr/data/funeos"
    newboot
    s35
    chmod 755 "$root/usr/data/funeos"
    expect "exit 0" eq "$rc" 0
    expect "logged" kmsg "marker not written"
    expect "no link without the marker" test ! -e "$root/usr/data/flatdap" -a ! -L "$root/usr/data/flatdap"
    finish data_marker_fails
}

t_data_mountpoint() {
    local want
    mkroot data_mountpoint
    olddir 0
    want=$(sums "$root/usr/data/flatdap")
    echo "ubi1_0 $root/data ubifs rw,sync 0 0" > "$root/proc/mounts"
    s35
    expect "a /data line does not count on the V1" eq "$(sums "$root/usr/data/flatdap")" "$want"
    echo "/dev/ubi1_0 $root/usr/data vfat rw 0 0" > "$root/proc/mounts"
    s35
    expect "not ubifs, nothing" test ! -e "$root/usr/data/funeos"
    echo "/dev/ubi1_0 $root/usr/data ubifs rw,sync 0 0" > "$root/proc/mounts"
    s35
    expect "moved at /usr/data" eq "$(sums "$root/usr/data/funeos")" "$want"
    finish data_mountpoint
}

dfw_in() {
    mkdir -p "$root/usr/libexec"
    cp "$repo/build/rootfs/usr/libexec/funeos-datafw" "$repo/build/rootfs/usr/libexec/funeos-bounded.sh" "$root/usr/libexec/"
}
nogone() {
    local n
    for n in $(seq 1 100); do
        compgen -G "$root/usr/data/funeos.gone.*" > /dev/null || return 0
        /bin/sleep 0.05
    done
    return 1
}

t_data_journal() {
    mkroot data_journal
    dfw_in
    boot
    expect "first boot kboot 1" eq "$(kboot)" 1
    echo '{"track":4}' > "$root/usr/data/funeos/state.json"
    mv "$root/usr/data/funeos" "$root/usr/data/funeos.old"
    mkdir "$root/usr/data/funeos.new"
    echo '{"track":9}' > "$root/usr/data/funeos.new/state.json"
    : > "$root/proc/mounts"
    boot
    expect "exit 0" eq "$rc" 0
    expect "a cut between the renames: the old copy back before the kboot mkdir" eq "$(kboot)" 2
    expect "the old files kept" eq "$(cat "$root/usr/data/funeos/state.json" 2> /dev/null)" '{"track":4}'
    expect "no old copy or stage left" test ! -e "$root/usr/data/funeos.old" -a ! -e "$root/usr/data/funeos.new"
    expect "the stage removed" nogone
    expect "logged" kmsg "funeos-data: datafw: journal: the old copy put back"
    expect "marker, no link" eval 'marked && nolink'
    mkdir "$root/usr/data/funeos.new"
    echo '{"track":9}' > "$root/usr/data/funeos.new/state.json"
    : > "$root/usr/data/funeos.new/.complete"
    mv "$root/usr/data/funeos" "$root/usr/data/funeos.old"
    : > "$root/proc/mounts"
    boot
    expect "a cut after the stage was complete: the restored copy in place" eq \
        "$(cat "$root/usr/data/funeos/state.json" 2> /dev/null)" '{"track":9}'
    expect "the restored copy's kboot started at 0" eq "$(kboot)" 1
    expect "no .complete, no old copy" test ! -e "$root/usr/data/funeos/.complete" -a ! -e "$root/usr/data/funeos.old"
    finish data_journal
}

t_data_journal_both() {
    mkroot data_journal_both
    dfw_in
    boot
    mkdir "$root/usr/data/funeos.old"
    echo old > "$root/usr/data/funeos.old/settings.ini"
    : > "$root/proc/mounts"
    boot
    expect "exit 0" eq "$rc" 0
    expect "two copies: both kept" eq "$(cat "$root/usr/data/funeos.old/settings.ini" 2> /dev/null)/$(kboot)" old/2
    expect "logged" kmsg "funeos-data: datafw: journal: two copies kept"
    rm -rf "${root:?}/usr/libexec"
    rm -f "$root/dev/kmsg"
    : > "$root/proc/mounts"
    boot
    expect "no helper in the image: S35 as before" eq "$rc/$(kboot)" 0/3
    expect "no helper: no journal line" test ! -e "$root/dev/kmsg"
    finish data_journal_both
}

r1root() {
    mkroot "$1"
    rm -f "$root/etc/init.d/S14_funeos_msc" "$root/etc/init.d/S22_funeos_zram" "$root/module_driver/v1_cpufreq.ko"
    printf 'tree abc123\nxImage 0f stock\nmodule soc_fb.ko 1d\nsets kernel fb\n' > "$root/etc/funeos-kernel"
}

t_r1_state() {
    local k want
    r1root r1_state
    boot
    expect "exit 0" eq "$rc" 0
    expect "kboot 1" eq "$(kboot)" 1
    expect "open soc_fb" eq "$(state vendor)" no
    expect "no zram" eq "$(state zram)" no
    expect "no cpufreq" eq "$(state cpufreq)" no
    expect "no msc" eq "$(state msc)" no
    expect "sets kernel fb" eq "$(state sets)" "kernel fb"
    expect "kernel id" eq "$(state tree)" abc123
    booted
    run "$init/S13_funeos_cpufreq" start
    expect "S13 exit 0" eq "$?" 0
    expect "no insmod from S13" eval '! called insmod'
    expect "kboot 0 after funeos ran" waited 0
    for k in 1 2 3; do
        echo $k > "$root/usr/data/funeos/kboot"
        : > "$root/proc/mounts"
        boot
        want=no
        ((k >= 2)) && want=yes
        expect "kboot $k vendor $want" eq "$(state vendor)" $want
    done
    rm -f "$root/usr/data/funeos/kboot"
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/kvendor"
    : > "$root/proc/mounts"
    boot
    expect "kvendor vendor" eq "$(state vendor)" yes
    finish r1_state
}

t_r1_base() {
    local k want
    r1root r1_base
    cp "$init/S22_funeos_zram" "$root/etc/init.d/"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nsets kernel base fb\n' > "$root/etc/funeos-kernel"
    boot
    expect "exit 0" eq "$rc" 0
    expect "zram yes" eq "$(state zram)" yes
    expect "base without the cpufreq set: cpufreq no" eq "$(state cpufreq)" no
    expect "open soc_fb" eq "$(state vendor)" no
    expect "sets kernel base fb" eq "$(state sets)" "kernel base fb"
    booted
    run "$init/S13_funeos_cpufreq" start
    expect "S13 exit 0" eq "$?" 0
    expect "no insmod from S13" eval '! called insmod'
    expect "kboot 0 after funeos ran" waited 0
    : > "$root/module_driver/v1_cpufreq.ko"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nmodule v1_cpufreq.ko 2e\nsets kernel base cpufreq fb\n' > "$root/etc/funeos-kernel"
    rm -f "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
    expect "cpufreq set: cpufreq yes" eq "$(state cpufreq)" yes
    expect "cpufreq set: zram yes" eq "$(state zram)" yes
    for k in 1 2; do
        echo $k > "$root/usr/data/funeos/kboot"
        : > "$root/proc/mounts"
        boot
        want=yes
        ((k >= 2)) && want=no
        expect "kboot $k zram $want" eq "$(state zram)" $want
        expect "kboot $k cpufreq $want" eq "$(state cpufreq)" $want
    done
    rm -f "$root/usr/data/funeos/kboot"
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nozram"
    : > "$root/proc/mounts"
    boot
    expect "nozram zram no" eq "$(state zram)" no
    expect "nozram cpufreq yes" eq "$(state cpufreq)" yes
    rm -f "$root/usr/data/funeos/dev/nozram" "$root/usr/data/funeos/kboot"
    : > "$root/usr/data/funeos/dev/nocpufreq"
    : > "$root/proc/mounts"
    boot
    expect "nocpufreq cpufreq no" eq "$(state cpufreq)" no
    expect "nocpufreq zram yes" eq "$(state zram)" yes
    finish r1_base
}

t_r1_default() {
    r1root r1_default
    cp "$init/S22_funeos_zram" "$root/etc/init.d/"
    mkdir -p "$root/module_driver/vendor"
    : > "$root/module_driver/soc_aic.ko"
    : > "$root/module_driver/vendor/soc_aic.ko"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nmodule soc_aic.ko 3f\nsets kernel base fb aic\n' > "$root/etc/funeos-kernel"
    boot
    expect "exit 0" eq "$rc" 0
    expect "sets kernel base fb aic" eq "$(state sets)" "kernel base fb aic"
    expect "open modules" eq "$(state vendor)" no
    expect "zram yes" eq "$(state zram)" yes
    expect "cpufreq no" eq "$(state cpufreq)" no
    expect "msc no" eq "$(state msc)" no
    echo 2 > "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
    expect "kboot 2: vendor yes" eq "$(state vendor)" yes
    expect "kboot 2: zram no" eq "$(state zram)" no
    expect "kboot 2: cpufreq no" eq "$(state cpufreq)" no
    expect "kboot 2: sets kept" eq "$(state sets)" "kernel base fb aic"
    sed "s|/tmp/funeos-kernel-state|$root/tmp/funeos-kernel-state|" "$here/rootfs/module_driver/soc_aic.sh" > "$root/module_driver/soc_aic.sh"
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run soc_aic.sh)
    expect "kboot 2: soc_aic.sh loads the vendor module" eq "$(grep '^insmod ' "$root/ev/calls" | cut -d' ' -f2)" vendor/soc_aic.ko
    finish r1_default
}

t_r1_msc_load() {
    local sh=$here/boards/r1/rootfs/module_driver/soc_msc.sh
    mscroot r1_msc_load
    rm -f "$root/etc/init.d/S22_funeos_zram" "$root/module_driver/v1_cpufreq.ko"
    sed "s|/tmp/funeos-kernel-state|$root/tmp/funeos-kernel-state|" "$sh" > "$root/module_driver/soc_msc.sh"
    loaded() {
        : > "$root/ev/calls"
        (cd "$root/module_driver" && run soc_msc.sh)
        grep '^insmod ' "$root/ev/calls"
    }
    boot
    expect "msc yes loads the open module" eq "$(loaded | cut -d' ' -f2)" ./soc_msc.ko
    expect "open load PC25" eval 'loaded | grep -q " msc1_pwr=PC25 msc1_pwr_enable_level=1 "'
    expect "open load no PA13" eval '! loaded | grep -q PA13'
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nomsc"
    again
    expect "nomsc loads vendor" eq "$(loaded | cut -d' ' -f2)" vendor/soc_msc.ko
    expect "vendor load PC25" eval 'loaded | grep -q " msc1_pwr=PC25 msc1_pwr_enable_level=1 "'
    expect "vendor load no PA13" eval '! loaded | grep -q PA13'
    finish r1_msc_load
}

lcd() {
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh")
    rc=$?
    grep -v '^sleep ' "$root/ev/calls" > "$root/ev/lcd"
}

t_r1_lcd() {
    local panel='insmod lcd_lg35583.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PA31 gpio_spi_cs=PA30 gpio_spi_sck=PA00 gpio_spi_mosi=PA01 spi_bus_num=5 vcc_regulator_name=bldo1 vccio_regulator_name=bldo2'
    local fb0='case "$1" in lcd_lg35583.ko) mkdir -p "$FUNEOS_ROOT/sys/class/graphics/fb0" ;; esac'
    local open=sys/module/soc_fb/parameters
    r1root r1_lcd
    stub rmmod '[ "$1" != soc_fb ] || rm -rf "$FUNEOS_ROOT/sys/module/soc_fb"'
    stub insmod "$fb0"
    mkdir -p "$root/$open"
    : > "$root/$open/funeos"
    lcd
    expect "panel up exit 0" eq "$rc" 0
    expect "panel up: one insmod" eq "$(cat "$root/ev/lcd")" "$panel"
    rm -rf "$root/sys/class/graphics"
    stub insmod 'case "$1" in vendor/soc_fb.ko) : > "$FUNEOS_ROOT/ev/vendor" ;; lcd_lg35583.ko) [ ! -e "$FUNEOS_ROOT/ev/vendor" ] || mkdir -p "$FUNEOS_ROOT/sys/class/graphics/fb0" ;; esac'
    lcd
    expect "no fb0 exit 0" eq "$rc" 0
    expect "no fb0: the stock soc_fb and the panel again" eq "$(cat "$root/ev/lcd")" "$(printf '%s\n' "$panel" \
        'rmmod lcd_lg35583' 'rmmod soc_fb' 'insmod vendor/soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1' "$panel")"
    expect "fb0 on the stock soc_fb" test -d "$root/sys/class/graphics/fb0"
    rm -rf "$root/sys/class/graphics" "$root/ev/vendor"
    stub insmod 'exit 0'
    lcd
    expect "stock soc_fb, no fb0: exit 0" eq "$rc" 0
    expect "stock soc_fb, no fb0: no retry" eq "$(cat "$root/ev/lcd")" "$panel"
    mkdir -p "$root/$open"
    : > "$root/$open/funeos"
    stub rmmod '[ "$1" != soc_fb ]'
    lcd
    expect "rmmod fails exit 0" eq "$rc" 0
    expect "rmmod fails: no stock insmod" eq "$(cat "$root/ev/lcd")" "$(printf '%s\n' "$panel" 'rmmod lcd_lg35583' 'rmmod soc_fb')"
    finish r1_lcd
}

t_r1_socfb() {
    local sh=$here/rootfs/module_driver/soc_fb.sh p='lcd_is_inited=0 frame_num=2 pan_display_sync=1'
    r1root r1_socfb
    sed "s|/tmp/funeos-kernel-state|$root/tmp/funeos-kernel-state|" "$sh" > "$root/module_driver/soc_fb.sh"
    socfb() {
        : > "$root/ev/calls"
        (cd "$root/module_driver" && run soc_fb.sh)
        rc=$?
    }
    printf 'vendor yes\n' > "$root/tmp/funeos-kernel-state"
    socfb
    expect "vendor yes exit 0" eq "$rc" 0
    expect "vendor yes: the stock module only" eq "$(cat "$root/ev/calls")" "insmod vendor/soc_fb.ko $p"
    printf 'vendor no\n' > "$root/tmp/funeos-kernel-state"
    stub insmod '[ "$1" != soc_fb.ko ]'
    socfb
    expect "open insmod fails exit 0" eq "$rc" 0
    expect "open insmod fails: the stock module after it" eq "$(cat "$root/ev/calls")" \
        "$(printf '%s\n' "insmod soc_fb.ko $p" "insmod vendor/soc_fb.ko $p")"
    stub insmod 'exit 0'
    socfb
    expect "open insmod exit 0" eq "$rc" 0
    expect "open insmod: the open module only" eq "$(cat "$root/ev/calls")" "insmod soc_fb.ko $p"
    finish r1_socfb
}

codecroot() {
    r1root "$1"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic codec\n' > "$root/etc/funeos-kernel"
    cp "$r1mod/codec_cs43131.sh" "$r1mod/x1600_hiby_r1_sound_card.sh" "$root/module_driver/"
    mkdir -p "$root/sys/module/soc_aic/parameters" "$root/sys/class/sound" "$root/sys/module/codec_cs43131/parameters"
    : > "$root/sys/module/soc_aic/parameters/linger"
    hooks
    stub rmmod 'exit 0'
    stub insmod 'case "$1" in
codec_cs43131.ko) [ -e "$FUNEOS_ROOT/usr/data/funeos/codecfail.pend" ] && echo pend >> "$FUNEOS_ROOT/ev/pendat" ;;
x1600_hiby_r1_sound_card.ko) if [ ! -e "$FUNEOS_ROOT/ev/nocard" ]; then i=$(cat "$FUNEOS_ROOT/ev/cardidx" 2> /dev/null || echo 0); mkdir -p "$FUNEOS_ROOT/sys/class/sound/card$i"; echo hibysoundcard > "$FUNEOS_ROOT/sys/class/sound/card$i/id"; fi ;;
esac'
}

hooks() {
    : > "$root/sys/module/soc_aic/parameters/codec_ops"
    printf '80001000 T aic_slave_trigger\t[soc_aic]\n' > "$root/proc/kallsyms"
}

codecload() {
    : > "$root/ev/calls"
    rm -rf "${root:?}/sys/class/sound/"* "$root/ev/pendat" "$root/dev/kmsg"
    (cd "$root/module_driver" && run codec_cs43131.sh && run x1600_hiby_r1_sound_card.sh)
    grep -E '^(insmod|rmmod) ' "$root/ev/calls" | cut -d' ' -f1,2 | paste -sd,
}

cfile() { cat "$root/usr/data/funeos/$1" 2> /dev/null || echo missing; }
pend() { [[ -e $root/usr/data/funeos/codecfail.pend ]]; }
cboot() {
    : > "$root/proc/mounts"
    rm -f "$root/usr/data/funeos/kboot"
    boot
}
s15() { run "$r1init/S15_funeos_codec" "$1"; }

t_r1_codec_load() {
    local open='insmod codec_cs43131.ko,insmod x1600_hiby_r1_sound_card.ko' f
    local vend='insmod vendor/codec_cs43131.ko,insmod vendor/x1600_hiby_r1_sound_card.ko'
    codecroot r1_codec_load
    f=$root/usr/data/funeos
    boot
    expect "open: the open pair, with no aic_codec_ops_set in kallsyms" eq "$(codecload)" "$open"
    expect "open: state" eq "$(state codec)" open
    expect "open: the pend written before the codec load" eq "$(cat "$root/ev/pendat" 2> /dev/null)" pend
    expect "open: the pend stays" pend
    expect "open: stock values" called "insmod codec_cs43131.ko cs43131_i2c_bus_num=3 cs43131_pwr_gpio=PB02 cs43131_pwr_en_level=1 cs43131_rst_gpio=PB21 cs43131_rst_en_level=1 cs43131_mute_gpio=-1 cs43131_mute_en_level=-1 cs43131_po_sel_gpio=-1 cs43131_po_sel_en_level=-1"
    expect "open: no count" eq "$(cfile codecfail)" missing

    cboot
    expect "pend from the last boot: the open pair" eq "$(codecload)" "$open"
    expect "pend from the last boot counts 1" eq "$(cfile codecfail)" 1
    expect "pend from the last boot: kmsg" kmsg "no clean close last boot, codecfail 1"
    rm -f "$f/codecfail" "$f/codecfail.pend"

    mkdir -p "$f/dev"
    : > "$f/dev/kvendor"
    cboot
    expect "vendor yes: the vendor pair" eq "$(codecload)" "$vend"
    expect "vendor yes: state" eq "$(state codec)" vendor
    expect "vendor yes: no pend" eval '! pend'
    rm -f "$f/dev/kvendor"

    : > "$f/dev/nocodec"
    cboot
    expect "nocodec: the vendor pair" eq "$(codecload)" "$vend"
    expect "nocodec: state" eq "$(state codec)" nocodec
    rm -f "$f/dev/nocodec"

    rm -f "$root/sys/module/soc_aic/parameters/codec_ops"
    printf '80001000 T aic_slave_trigger\t[soc_aic]\n80001100 T aic_codec_ops_set\t[soc_aic]\n' > "$root/proc/kallsyms"
    cboot
    expect "no codec_ops marker (a kit soc_aic), linger and aic_codec_ops_set in kallsyms: the vendor pair" eq \
        "$(codecload)" "$vend"
    rm -f "$root/sys/module/soc_aic/parameters/linger"
    cboot
    expect "no codec_ops and no linger parameter (the vendor soc_aic): the vendor pair" eq "$(codecload)" "$vend"
    expect "the vendor soc_aic: state" eq "$(state codec)" vendor
    : > "$root/sys/module/soc_aic/parameters/linger"
    hooks
    rm -f "$root/sys/module/soc_aic/parameters/linger"
    cboot
    expect "no linger parameter (hookless soc_aic): the vendor pair" eq "$(codecload)" "$vend"
    expect "no linger parameter: state" eq "$(state codec)" vendor
    : > "$root/sys/module/soc_aic/parameters/linger"

    echo 2 > "$f/codecfail"
    cboot
    expect "codecfail 2: the vendor pair" eq "$(codecload)" "$vend"
    expect "codecfail 2: state" eq "$(state codec)" "failed 2"
    rm -f "$f/codecfail"
    echo 2 > "$f/codechang"
    cboot
    expect "codechang 2: the vendor pair" eq "$(codecload)" "$vend"
    expect "codechang 2: state" eq "$(state codec)" "hang 2"
    rm -f "$f/codechang"

    cboot
    chmod 555 "$f"
    expect "unwritable data: the vendor pair" eq "$(codecload)" "$vend"
    expect "unwritable data: state" eq "$(state codec)" "failed data"
    chmod 755 "$f"
    rm -f "$f/codecfail.pend"

    cboot
    : > "$root/ev/nocard"
    expect "card missing: falls back" eq "$(codecload)" "$open,rmmod x1600_hiby_r1_sound_card,rmmod codec_cs43131,$vend"
    expect "card missing counts 1" eq "$(cfile codecfail)" 1
    expect "card missing: pend removed" eval '! pend'
    expect "card missing: state" eq "$(state codec)" "failed 1"
    expect "card missing: kmsg" kmsg "card missing, vendor pair, codecfail 1"
    rm -f "$root/ev/nocard" "$f/codecfail"
    echo 2 > "$root/ev/cardidx"
    cboot
    expect "card at index 2: the open pair" eq "$(codecload)" "$open"
    rm -f "$root/ev/cardidx" "$f/codecfail.pend"
    finish r1_codec_load
}

t_r1_codec_hang() {
    local open='insmod codec_cs43131.ko,insmod x1600_hiby_r1_sound_card.ko' f
    local vend='insmod vendor/codec_cs43131.ko,insmod vendor/x1600_hiby_r1_sound_card.ko'
    codecroot r1_codec_hang
    f=$root/usr/data/funeos
    mkdir -p "$f"
    printf 'hang task 120 (funeos) S futex_wait\nhang stack 120 [<80301234>] aic_ops_stop+0x40/0x1a0 [soc_aic]\nhang task 121 (fd-out) S hrtimer\nhang d_tasks 0\n' > "$f/hang.log"
    boot
    codecload > /dev/null
    expect "aic_ in a sleeping thread counts nothing" eq "$(cfile codechang)" missing
    rm -f "$f/codecfail.pend"
    printf 'hang task 130 (funeos) S futex_wait\nhang task 131 (fd-out) D snd_pcm_drain\nhang stack 131 [<80301234>] aic_ops_stop+0x40/0x1a0 [soc_aic]\nhang d_tasks 1\n' > "$f/hang.log"
    cboot
    codecload > /dev/null
    expect "a D state thread naming aic_ counts 1" eq "$(cfile codechang)" 1
    expect "hang: kmsg" kmsg "hang in codec or aic, codechang 1"
    rm -f "$f/codecfail.pend"
    cboot
    codecload > /dev/null
    expect "the same hang.log counts once" eq "$(cfile codechang)" 1
    echo 1 > "$root/sys/module/codec_cs43131/parameters/clean_closes"
    s15 wait
    expect "clean close: pend removed" eval '! pend'
    expect "clean close: codecfail 0" eq "$(cfile codecfail)" 0
    expect "clean close keeps codechang" eq "$(cfile codechang)" 1
    printf 'hang task 140 (fd-out) D cs43131_quiet\nhang stack 140 [<80301250>] cs43131_quiet+0x20/0x90 [codec_cs43131]\n' > "$f/hang.log"
    cboot
    expect "a second hang after a clean close: the vendor pair on the third boot" eq "$(codecload)" "$vend"
    expect "a second hang after a clean close counts 2" eq "$(cfile codechang)" 2
    expect "codechang 2: state hang 2" eq "$(state codec)" "hang 2"
    finish r1_codec_hang
}

t_r1_codec_init() {
    local f
    codecroot r1_codec_init
    f=$root/usr/data/funeos
    boot
    codecload > /dev/null
    expect "pend after the open load" pend
    echo 0 > "$root/sys/module/codec_cs43131/parameters/opens"
    echo 0 > "$root/sys/module/codec_cs43131/parameters/clean_closes"
    s15 stop
    expect "stop, opens 0: pend removed" eval '! pend'
    expect "stop, opens 0: counts stay" eq "$(cfile codecfail)" missing
    echo > "$f/codecfail.pend"
    echo 1 > "$root/sys/module/codec_cs43131/parameters/opens"
    s15 stop
    expect "stop, opens 1: pend kept" pend
    s15 start
    expect "start with codec open exits 0" eq "$?" 0
    echo 1 > "$root/sys/module/codec_cs43131/parameters/clean_closes"
    expect "the waiter clears the pend" until_gone
    expect "the waiter kmsg" until_kmsg "clean close, codecfail 0"
    expect "the waiter writes codecfail 0" eq "$(cfile codecfail)" 0
    echo > "$f/codecfail.pend"
    sed -i 's/^codec open$/codec vendor/' "$root/tmp/funeos-kernel-state"
    s15 start
    /bin/sleep 0.5
    expect "start with codec vendor spawns no waiter" pend
    finish r1_codec_init
}

t_r1_codec_bad() {
    local f m i want
    local vend='insmod vendor/codec_cs43131.ko,insmod vendor/x1600_hiby_r1_sound_card.ko'
    codecroot r1_codec_bad
    f=$root/usr/data/funeos
    m=$root/sys/module/codec_cs43131/parameters
    for i in 1 2; do
        cboot
        codecload > /dev/null
        expect "bad boot $i: the open pair" eq "$(state codec)" open
        want=$((i - 1))
        echo 0 > "$m/clean_closes"
        echo 1 > "$m/bad"
        echo 1 > "$m/live_off"
        echo 0 > "$m/failed"
        echo 3 > "$m/recovers"
        s15 start
        echo 1 > "$m/clean_closes"
        expect "bad boot $i: the waiter marks the boot bad" until_kmsg "pend kept, codecfail $want"
        expect "bad boot $i: pend present" pend
        expect "bad boot $i: codecfail $want kept" eq "$(cfile codecfail)" "$want"
        s15 stop
        expect "bad boot $i: stop keeps the pend" pend
    done
    cboot
    expect "third boot after two bad boots: the vendor pair" eq "$(codecload)" "$vend"
    expect "third boot: state" eq "$(state codec)" "failed 2"
    rm -f "$f/codecfail.pend"
    echo 0 > "$m/bad"
    echo 1 > "$f/codecfail.was"
    echo 1 > "$m/bad"
    s15 stop
    expect "stop on a bad boot with no pend writes it" pend
    expect "stop on a bad boot restores codecfail" eq "$(cfile codecfail)" 1
    finish r1_codec_bad
}

remoteroot() {
    r1root "$1"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic remote\n' > "$root/etc/funeos-kernel"
    cp "$r1mod/sa_earpods_adc.sh" "$root/module_driver/"
    mkdir -p "$root/sys/module/sa_earpods_adc/parameters" "$root/sys/class/regulator/regulator.3" \
        "$root/sys/class/regulator/regulator.7"
    echo dcdc1 > "$root/sys/class/regulator/regulator.3/name"
    echo enabled > "$root/sys/class/regulator/regulator.3/state"
    echo aldo4 > "$root/sys/class/regulator/regulator.7/name"
    echo disabled > "$root/sys/class/regulator/regulator.7/state"
    : > "$root/ev/lastq"
    stub rmmod 'exit 0'
    stub insmod 'case "$1" in
sa_earpods_adc.ko)
    [ -e "$FUNEOS_ROOT/usr/data/funeos/remotefail.pend" ] && echo pend >> "$FUNEOS_ROOT/ev/pendat"
    for a in "$@"; do last=$a; done
    [ "$last" = sea_pwr_name=none ] && exit 1
    [ -e "$FUNEOS_ROOT/ev/insmodfail" ] && exit 1
    [ -e "$FUNEOS_ROOT/ev/unbound" ] || mkdir -p "$FUNEOS_ROOT/sys/bus/platform/drivers/earpods_adc/earpods_adc"
    ;;
vendor/sa_earpods_adc.ko)
    mkdir -p "$FUNEOS_ROOT/sys/devices/platform/earpods_adc/earpods_adc"
    : > "$FUNEOS_ROOT/sys/devices/platform/earpods_adc/earpods_adc/earpods_adc_sw"
    ;;
esac'
    stub sleep 'q=$FUNEOS_ROOT/ev/lastq
v=$FUNEOS_ROOT/sys/module/sa_earpods_adc/parameters/last_pass_ms
if [ ! -s "$q" ]; then
    : > "$FUNEOS_ROOT/tmp/funeos-remote.hang"
    exit 0
fi
n=$(head -n 1 "$q")
sed -i 1d "$q"
if [ "$n" = missing ]; then rm -f "$v"; else echo "$n" > "$v"; fi'
}

remoteload() {
    : > "$root/ev/calls"
    rm -rf "$root/sys/bus/platform/drivers/earpods_adc" "$root/sys/devices/platform/earpods_adc" "$root/ev/pendat" \
        "$root/dev/kmsg"
    (cd "$root/module_driver" && run sa_earpods_adc.sh)
    grep -E '^(insmod|rmmod) ' "$root/ev/calls" | cut -d' ' -f1,2 | paste -sd,
}

rfile() { cat "$root/usr/data/funeos/$1" 2> /dev/null || echo missing; }
rpend() { [[ -e $root/usr/data/funeos/remotefail.pend ]]; }
offwritten() { [[ $(cat "$root/sys/devices/platform/earpods_adc/earpods_adc/earpods_adc_sw" 2> /dev/null) == off ]]; }
rparam() { echo "$2" > "$root/sys/module/sa_earpods_adc/parameters/$1"; }
s16() { run "$r1init/S16_funeos_remote" "$1"; }
stock_remote='sea_adc_channel=2 sea_sdev_name=headset sea_pwr_name=aldo4 sea_play_pause_min=0 sea_play_pause_max=10 sea_volume_up_min=50 sea_volume_up_max=250 sea_volume_down_min=350 sea_volume_down_max=550 sea_poll_ms=10 sea_play_pause_press_hold_ms=500 sea_play_pause_press_hold_repeat_ms=200 sea_play_pause_release_reset_ms=500'
ropen='insmod sa_earpods_adc.ko'
rvend='insmod vendor/sa_earpods_adc.ko'

t_r1_remote_open() {
    remoteroot r1_remote_open
    boot
    expect "the open module" eq "$(remoteload)" "$ropen"
    expect "state open" eq "$(state remote)" open
    expect "the pend written before the load" eq "$(cat "$root/ev/pendat" 2> /dev/null)" pend
    expect "the pend stays" rpend
    expect "stock values" called "insmod sa_earpods_adc.ko $stock_remote"
    expect "no count" eq "$(rfile remotefail)" missing
    expect "no vendor off write" eval '! offwritten'
    finish r1_remote_open
}

t_r1_remote_noremote() {
    remoteroot r1_remote_noremote
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/noremote"
    boot
    expect "noremote: the vendor module" eq "$(remoteload)" "$rvend"
    expect "noremote: state" eq "$(state remote)" noremote
    expect "noremote: stock values" called "insmod vendor/sa_earpods_adc.ko $stock_remote"
    expect "noremote: no off write" eval '! offwritten'
    expect "noremote: no pend" eval '! rpend'
    finish r1_remote_noremote
}

t_r1_remote_vendor() {
    remoteroot r1_remote_vendor
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/kvendor"
    boot
    expect "vendor yes: the vendor module" eq "$(remoteload)" "$rvend"
    expect "vendor yes: state" eq "$(state remote)" vendor
    expect "vendor yes: off written" offwritten
    expect "vendor yes: no pend" eval '! rpend'
    finish r1_remote_vendor
}

t_r1_remote_vendor_off() {
    local g
    remoteroot r1_remote_vendor_off
    g=$root/sys/class/regulator/regulator.7
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/kvendor"
    boot
    remoteload > /dev/null
    expect "disabled: off written" offwritten
    expect "disabled: bias off kmsg" kmsg "vendor, bias off (disabled)"
    echo enabled > "$g/state"
    rboot
    remoteload > /dev/null
    expect "enabled: bias on kmsg" kmsg "vendor, bias on (enabled)"
    rm -rf "$g"
    rboot
    remoteload > /dev/null
    expect "no aldo4: bias on kmsg" kmsg "vendor, bias on (none)"
    rm -f "$root/usr/data/funeos/dev/kvendor"
    : > "$root/usr/data/funeos/dev/noremote"
    rboot
    remoteload > /dev/null
    expect "noremote: no rail kmsg" eval '! kmsg "vendor, bias"'
    finish r1_remote_vendor_off
}

rboot() {
    : > "$root/proc/mounts"
    rm -f "$root/usr/data/funeos/kboot"
    boot
}

t_r1_remote_failed_load() {
    remoteroot r1_remote_failed_load
    : > "$root/ev/insmodfail"
    boot
    expect "failed load: falls back" eq "$(remoteload)" "$ropen,$rvend"
    expect "failed load: remotefail 1" eq "$(rfile remotefail)" 1
    expect "failed load: pend gone" eval '! rpend'
    expect "failed load: state" eq "$(state remote)" "failed load"
    expect "failed load: kmsg" kmsg "funeos-remote: failed load"
    expect "failed load: off written" offwritten
    expect "failed load: rail checked" kmsg "vendor, bias off (disabled)"
    finish r1_remote_failed_load
}

t_r1_remote_unbound() {
    remoteroot r1_remote_unbound
    : > "$root/ev/unbound"
    boot
    expect "unbound: ours removed, the vendor in the same boot" eq "$(remoteload)" "$ropen,rmmod sa_earpods_adc,$rvend"
    expect "unbound: remotefail 1" eq "$(rfile remotefail)" 1
    expect "unbound: pend gone" eval '! rpend'
    expect "unbound: state" eq "$(state remote)" "failed unbound"
    expect "unbound: off written" offwritten
    finish r1_remote_unbound
}

t_r1_remote_failtest() {
    remoteroot r1_remote_failtest
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/remotefailtest"
    boot
    expect "failtest: falls back" eq "$(remoteload)" "$ropen,$rvend"
    expect "failtest: sea_pwr_name=none last" called "insmod sa_earpods_adc.ko $stock_remote sea_pwr_name=none"
    expect "failtest: state" eq "$(state remote)" failtest
    expect "failtest: kmsg" kmsg "funeos-remote: failed load"
    expect "failtest: remotefail 1" eq "$(rfile remotefail)" 1
    expect "failtest: off written" offwritten
    rm -f "$root/usr/data/funeos/dev/remotefailtest" "$root/usr/data/funeos/remotefail"
    rboot
    expect "flag removed: open" eq "$(remoteload)" "$ropen"
    expect "flag removed: state open" eq "$(state remote)" open
    finish r1_remote_failtest
}

t_r1_remote_counter() {
    remoteroot r1_remote_counter
    boot
    remoteload > /dev/null
    rboot
    expect "pend at boot: still open" eq "$(remoteload)" "$ropen"
    expect "pend at boot counts 1" eq "$(rfile remotefail)" 1
    expect "pend at boot: kmsg" kmsg "no clean start last boot, remotefail 1"
    rboot
    expect "remotefail 2: the vendor" eq "$(remoteload)" "$rvend"
    expect "remotefail 2: state" eq "$(state remote)" "failed 2"
    expect "remotefail 2: off written" offwritten
    echo 0 > "$root/usr/data/funeos/remotefail"
    rboot
    expect "reset by hand: open" eq "$(remoteload)" "$ropen"
    finish r1_remote_counter
}

t_r1_remote_nodata() {
    remoteroot r1_remote_nodata
    boot
    sed -i '/^data mounted$/d' "$root/tmp/funeos-kernel-state"
    expect "no data: the vendor" eq "$(remoteload)" "$rvend"
    expect "no data: state" eq "$(state remote)" "failed data"
    expect "no data: off written" offwritten
    rboot
    chmod 555 "$root/usr/data/funeos"
    expect "unwritable data: the vendor" eq "$(remoteload)" "$rvend"
    expect "unwritable data: state" eq "$(state remote)" "failed data"
    chmod 755 "$root/usr/data/funeos"
    finish r1_remote_nodata
}

t_r1_remote_hang() {
    remoteroot r1_remote_hang
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/remotehang"
    boot
    expect "remotehang 2: the vendor" eq "$(remoteload)" "$rvend"
    expect "remotehang 2: state" eq "$(state remote)" "hang 2"
    expect "remotehang 2: off written" offwritten
    echo 1 > "$root/usr/data/funeos/remotehang"
    rboot
    expect "remotehang 1: open" eq "$(remoteload)" "$ropen"
    finish r1_remote_hang
}

t_r1_remote_watchdog() {
    local m
    remoteroot r1_remote_watchdog
    m=$root/sys/module/sa_earpods_adc/parameters
    boot
    remoteload > /dev/null
    rm -f "$root/usr/data/funeos/remotefail.pend"
    printf '100\n6000\n100\n6000\n100\n' > "$root/ev/lastq"
    s16 wait
    expect "over 5000 once: nothing" eq "$(rfile remotehang)" missing
    rm -f "$root/tmp/funeos-remote.hang"
    printf '100\n6000\n6000\n' > "$root/ev/lastq"
    s16 wait
    expect "over 5000 twice: remotehang 1" eq "$(rfile remotehang)" 1
    expect "over 5000 twice: kmsg" kmsg "loop stalled, remotehang 1"
    printf '6000\n6000\n' > "$root/ev/lastq"
    s16 wait
    expect "once per boot" eq "$(rfile remotehang)" 1
    rm -f "$root/tmp/funeos-remote.hang" "$root/usr/data/funeos/remotehang"
    printf 'missing\nmissing\n' > "$root/ev/lastq"
    s16 wait
    expect "the param file missing twice: remotehang 1" eq "$(rfile remotehang)" 1
    rm -f "$root/tmp/funeos-remote.hang" "$root/usr/data/funeos/remotehang"
    printf 'x\n\n' > "$root/ev/lastq"
    s16 wait
    expect "a non numeric read twice: remotehang 1" eq "$(rfile remotehang)" 1
    finish r1_remote_watchdog
}

t_r1_remote_stop() {
    remoteroot r1_remote_stop
    boot
    remoteload > /dev/null
    rparam passes 50
    rparam last_pass_ms 3000
    s16 stop
    expect "stalled at stop: pend kept" rpend
    expect "stalled at stop: remotehang 1" eq "$(rfile remotehang)" 1
    expect "stalled at stop: kmsg" kmsg "loop stalled at stop, remotehang 1"
    sed -i 's/^remote open$/remote vendor/' "$root/tmp/funeos-kernel-state"
    s16 stop
    expect "remote vendor: stop counts nothing" eq "$(rfile remotehang)" 1
    finish r1_remote_stop
}

t_r1_remote_stop_late() {
    remoteroot r1_remote_stop_late
    boot
    remoteload > /dev/null
    rm -f "$root/usr/data/funeos/remotefail.pend"
    rparam passes 500
    rparam last_pass_ms 3000
    s16 stop
    expect "pend gone, stalled: remotehang 1" eq "$(rfile remotehang)" 1
    : > "$root/tmp/funeos-remote.hang"
    s16 stop
    expect "the watchdog counted this boot: still 1" eq "$(rfile remotehang)" 1
    rm -f "$root/tmp/funeos-remote.hang" "$root/usr/data/funeos/remotehang"
    rm -f "$root/sys/module/sa_earpods_adc/parameters/last_pass_ms"
    s16 stop
    expect "the param file missing at stop: 1" eq "$(rfile remotehang)" 1
    finish r1_remote_stop_late
}

t_r1_remote_short() {
    remoteroot r1_remote_short
    boot
    remoteload > /dev/null
    echo 1 > "$root/usr/data/funeos/remotehang"
    rparam passes 1
    rparam last_pass_ms 10
    s16 stop
    expect "a short session: pend removed" eval '! rpend'
    expect "a clean stop: remotehang 0" eq "$(rfile remotehang)" 0
    rboot
    expect "next boot: open" eq "$(remoteload)" "$ropen"
    expect "next boot: nothing counted" eq "$(rfile remotefail)" missing
    rparam passes 0
    rparam last_pass_ms 10
    s16 stop
    expect "no pass yet: pend kept" rpend
    finish r1_remote_short
}

t_r1_remote_waiter() {
    local n
    remoteroot r1_remote_waiter
    boot
    remoteload > /dev/null
    rparam passes 20
    rparam last_pass_ms 12
    s16 start
    expect "start exits 0" eq "$?" 0
    expect "the waiter clears the pend" until_rgone
    expect "the waiter kmsg" until_kmsg "running, remotefail 0"
    expect "remotefail 0" eq "$(rfile remotefail)" 0
    rboot
    remoteload > /dev/null
    rparam passes 19
    rm -f "$root/tmp/funeos-remote.hang"
    s16 start
    expect "passes 19: the waiter polls" until_file "$root/tmp/funeos-remote.hang"
    expect "passes 19: pend kept" rpend
    rm -f "$root/usr/data/funeos/remotefail.pend"
    expect "the waiter ends with the pend gone" until_nowaiter
    sed -i 's/^remote open$/remote vendor/' "$root/tmp/funeos-kernel-state"
    : > "$root/ev/calls"
    s16 start
    expect "remote vendor: no waiter" eval '! waiting && ! called sleep'
    finish r1_remote_waiter
}

until_file() {
    local n
    for n in $(seq 1 200); do
        [[ -e $1 ]] && return 0
        /bin/sleep 0.05
    done
    return 1
}

waiting() {
    local w
    for w in $(pgrep -f "S16_funeos_remote wait"); do
        grep -qz "^FUNEOS_ROOT=$root\$" "/proc/$w/environ" 2> /dev/null && return 0
    done
    return 1
}

until_nowaiter() {
    local n
    for n in $(seq 1 200); do
        waiting || return 0
        /bin/sleep 0.05
    done
    return 1
}

until_rgone() {
    local n
    for n in $(seq 1 100); do
        rpend || return 0
        /bin/sleep 0.05
    done
    return 1
}

t_r1_remote_jack_line() {
    local j
    remoteroot r1_remote_jack_line
    for j in open vendor "failed 2"; do
        rboot
        rm -f "$root/usr/data/funeos/remotefail.pend"
        sed -i '/^jack /d' "$root/tmp/funeos-kernel-state"
        echo "jack $j" >> "$root/tmp/funeos-kernel-state"
        expect "jack $j: open" eq "$(remoteload)" "$ropen"
        expect "jack $j: state open" eq "$(state remote)" open
        expect "jack $j: kept" eq "$(state jack)" "$j"
    done
    finish r1_remote_jack_line
}

until_kmsg() {
    local n
    for n in $(seq 1 100); do
        kmsg "$1" && return 0
        /bin/sleep 0.05
    done
    return 1
}

until_gone() {
    local n
    for n in $(seq 1 100); do
        pend || return 0
        /bin/sleep 0.05
    done
    return 1
}

psroot() {
    mkroot "$1"
    mkdir -p "$root/sys/fs/pstore" "$root/proc/sys/kernel" "$root/usr/bin" "$root/ev/reg"
    booted
    stub devmem 'f=$FUNEOS_ROOT/ev/reg/$1
if [ $# -ge 3 ]; then echo "$3" > "$f"; exit 0; fi
[ -f "$f" ] && cat "$f"'
    stub mount '[ "$2" = pstore ] && exit "$(cat "$FUNEOS_ROOT/ev/rc.pstore" 2> /dev/null || echo 0)"
echo "$5 $6 ubifs rw,sync 0 0" >> "$FUNEOS_ROOT/proc/mounts"'
    printf '#!/bin/sh\necho "funeos-wdt $*" >> "$FUNEOS_ROOT/ev/calls"\necho $$ > "$FUNEOS_ROOT/tmp/funeos/funeos-wdt.pid"\n' \
        > "$root/usr/bin/funeos-wdt"
    chmod 755 "$root/usr/bin/funeos-wdt"
    stub sleep '/bin/sleep 0.01'
    : > "$root/dev/pmsg0"
    regs 0x00000001 0xACD4C23C
}
no_waiter() {
    local p
    for p in $(pgrep -f "S10z_funeos_pstore wait"); do
        grep -qzx "FUNEOS_ROOT=$root" "/proc/$p/environ" 2> /dev/null && return 1
    done
    return 0
}
regs() {
    until_ok no_waiter
    echo "$1" > "$root/ev/reg/0x10000008"
    echo "$2" > "$root/ev/reg/0x10000034"
}
psfile() { printf '%b' "$2" > "$root/sys/fs/pstore/$1"; }
panic_rec() { psfile dmesg-ramoops-0 'Panic#1 Part1\n<0>[ 12.3] Kernel panic - not syncing: sysrq triggered crash\n'; }
pstore() {
    run "$init/S10z_funeos_pstore" "${1:-start}"
    rc=$?
}
psboot() {
    until_ok no_waiter
    boot
    pstore
}
ps() { grep "^$1 " "$root/tmp/funeos-pstore-state" 2> /dev/null | cut -d' ' -f2-; }
kc() { ls "$root/usr/data/funeos/kcrash" 2> /dev/null | grep '^k' | tr '\n' ' '; }
strike() { cat "$root/usr/data/funeos/kstrike" 2> /dev/null || echo missing; }
petted() { until_ok called "funeos-wdt"; }
wdt_is() { [[ $(ps wdt) == "$1" ]]; }
unpetted() { /bin/sleep 0.5; ! called "funeos-wdt"; }
until_ok() {
    local n
    for n in $(seq 1 100); do
        "$@" && return 0
        /bin/sleep 0.05
    done
    return 1
}
kv() { cat "$root/proc/sys/kernel/$1" 2> /dev/null; }
info() { grep "^$2 " "$root/usr/data/funeos/kcrash/$1/info" 2> /dev/null | cut -d' ' -f2-; }

t_ps_poweron() {
    psroot ps_poweron
    psboot
    expect "exit 0" eq "$rc" 0
    expect "kind poweron" eq "$(ps kind)" poweron
    expect "no record" eq "$(ps record)" none
    expect "no kcrash" eq "$(kc)" ""
    expect "raw registers" eq "$(ps rsr) $(ps cpspr)" "0x00000001 0xacd4c23c"
    expect "pstore mounted" eq "$(ps pstore)" mounted
    expect "strikes 0" eq "$(strike)" 0
    expect "armed" eq "$(ps armed)" yes
    expect "softlockup_panic 1" eq "$(kv softlockup_panic)" 1
    expect "watchdog_thresh 5" eq "$(kv watchdog_thresh)" 5
    expect "the petter started" petted
    expect "kmsg line" kmsg "funeos-pstore: poweron, armed yes"
    finish ps_poweron
}

t_ps_reboot() {
    psroot ps_reboot
    regs 0x00000002 0x00003535
    psfile pmsg-ramoops-0 '1.5 funeos.sh[300]: start 301\n2.0 funeos.sh[300]: dreboot held\n'
    psboot
    expect "kind reboot" eq "$(ps kind)" reboot
    expect "no record for a reboot" eq "$(kc)" ""
    expect "armed" eq "$(ps armed)" yes
    finish ps_reboot
}

t_ps_dreboot() {
    psroot ps_dreboot
    regs 0x00000002 0x00003535
    psfile pmsg-ramoops-0 '81.2 funeos.sh[300]: child 301 in D for 60 s, rebooting\n81.9 funeos.sh[300]: dreboot\n'
    psboot
    expect "kind dreboot" eq "$(ps kind)" dreboot
    expect "record k000001" eq "$(ps record)" k000001
    expect "the record holds the pmsg file" grep -q ": dreboot$" "$root/usr/data/funeos/kcrash/k000001/pmsg-ramoops-0"
    expect "info kind" eq "$(info k000001 kind)" dreboot
    expect "a dreboot is no strike" eq "$(strike)" 0
    expect "kmsg names the record" kmsg "funeos-pstore: k000001 dreboot, armed yes"
    finish ps_dreboot
}

t_ps_recovery() {
    psroot ps_recovery
    regs 0x00000002 0x00001A1A
    psboot
    expect "kind recovery" eq "$(ps kind)" recovery
    expect "no record" eq "$(kc)" ""
    regs 0x00000000 0x00001A1A
    psboot
    expect "the recovery signature without a watchdog reset" eq "$(ps kind)" recovery
    finish ps_recovery
}

t_ps_panic() {
    psroot ps_panic
    regs 0x00000002 0x00003535
    panic_rec
    psfile console-ramoops-0 '<4>[ 12.2] sysrq: SysRq : Trigger a crash\n'
    psboot
    expect "kind panic" eq "$(ps kind)" panic
    expect "record" eq "$(ps record)" k000001
    expect "the dmesg record kept" grep -q "sysrq triggered crash" "$root/usr/data/funeos/kcrash/k000001/dmesg-ramoops-0"
    expect "the console kept" test -s "$root/usr/data/funeos/kcrash/k000001/console-ramoops-0"
    expect "info registers" eq "$(info k000001 rsr) $(info k000001 cpspr)" "0x00000002 0x00003535"
    expect "kernel state copied" grep -q "^data mounted$" "$root/usr/data/funeos/kcrash/k000001/kernel-state"
    expect "strike 1" eq "$(strike)" 1
    expect "still armed at 1" eq "$(ps armed)" yes
    finish ps_panic
}

t_ps_lockup() {
    psroot ps_lockup
    regs 0x00000002 0x00003535
    psfile dmesg-ramoops-0 'Panic#1 Part1\n<0>[ 40.1] BUG: soft lockup - CPU#0 stuck for 11s! [insmod:812]\n<0>[ 40.2] Kernel panic - not syncing: softlockup: hung tasks\n'
    psboot
    expect "kind lockup" eq "$(ps kind)" lockup
    expect "record" eq "$(info k000001 kind)" lockup
    expect "strike 1" eq "$(strike)" 1
    finish ps_lockup
}

t_ps_oops() {
    psroot ps_oops
    regs 0x00000002 0x00000000
    psfile dmesg-ramoops-0 'Oops#1 Part1\n<1>[ 5.0] CPU 0 Unable to handle kernel paging request at virtual address 00000000\n'
    psboot
    expect "kind oops" eq "$(ps kind)" oops
    expect "the reset beside it" eq "$(ps reset)" wdt
    expect "info reset" eq "$(info k000001 reset)" wdt
    expect "the watchdog reset counts" eq "$(strike)" 1
    regs 0x00000002 0x00003535
    psfile dmesg-ramoops-1 'Oops#2 Part1\n<1>[ 5.0] oops\n'
    psboot
    expect "oops then a reboot" eq "$(ps kind) $(ps reset)" "oops reboot"
    expect "an oops with a reboot leaves the strikes" eq "$(strike)" 1
    finish ps_oops
}

t_ps_wdt() {
    psroot ps_wdt
    regs 0x00000002 0xACD4C23C
    psfile console-ramoops-0 '<3>[ 900.1] last line\n'
    psfile pmsg-ramoops-0 '899.0 devtest tap start\n'
    psboot
    expect "kind wdt" eq "$(ps kind)" wdt
    expect "record" eq "$(ps record)" k000001
    expect "console in the record" grep -q "last line" "$root/usr/data/funeos/kcrash/k000001/console-ramoops-0"
    expect "pmsg in the record" grep -q "devtest tap start" "$root/usr/data/funeos/kcrash/k000001/pmsg-ramoops-0"
    expect "strike 1" eq "$(strike)" 1
    expect "kmsg" kmsg "funeos-pstore: k000001 wdt, armed yes"
    finish ps_wdt
}

t_ps_panic_then_wdt() {
    psroot ps_panic_then_wdt
    regs 0x00000002 0x00000000
    panic_rec
    psboot
    expect "a panic record wins over the watchdog reset" eq "$(ps kind)" panic
    finish ps_panic_then_wdt
}

t_ps_ring() {
    local n
    psroot ps_ring
    for n in 1 2 3 4; do
        mkdir -p "$root/usr/data/funeos/kcrash/k00000$n"
        echo "kind wdt" > "$root/usr/data/funeos/kcrash/k00000$n/info"
    done
    regs 0x00000002 0x00000000
    psboot
    expect "a fifth made, the oldest gone" eq "$(kc)" "k000002 k000003 k000004 k000005 "
    regs 0x00000002 0x00003535
    psboot
    expect "a reboot makes none" eq "$(kc)" "k000002 k000003 k000004 k000005 "
    regs 0x00000001 0x00000000
    psboot
    expect "a power on makes none" eq "$(kc)" "k000002 k000003 k000004 k000005 "
    finish ps_ring
}

t_ps_erase() {
    psroot ps_erase
    regs 0x00000002 0x00003535
    panic_rec
    psfile dmesg-ramoops-1 'Oops#1 Part1\nx\n'
    psfile console-ramoops-0 'console\n'
    psfile pmsg-ramoops-0 'pmsg\n'
    psboot
    expect "dmesg removed" eq "$(ls "$root/sys/fs/pstore" | grep -c dmesg)" 0
    expect "pmsg removed" test ! -e "$root/sys/fs/pstore/pmsg-ramoops-0"
    expect "console kept" test -s "$root/sys/fs/pstore/console-ramoops-0"
    finish ps_erase
}

regwrites() { grep "^devmem 0x[0-9a-f]* 32 " "$root/ev/calls" | cut -d' ' -f2,4 | tr '\n' ';'; }

t_ps_clear_regs() {
    psroot ps_clear_regs
    regs 0x00000002 0x00003535
    psboot
    expect "CPSPR cleared through the unlock, RSR cleared after" until_ok rsr_cleared
    finish ps_clear_regs
}
rsr_cleared() { [[ $(regwrites) == "0x10000038 0x5a5a;0x10000034 0;0x10000038 0;0x10000008 0;" ]]; }

t_ps_rsr_late() {
    psroot ps_rsr_late
    stub sleep '/bin/sleep 0.02'
    rm -f "$root/tmp/funeos/funeos.booted"
    regs 0x00000002 0x00003535
    psboot
    expect "CPSPR cleared at boot" eq "$(regwrites)" "0x10000038 0x5a5a;0x10000034 0;0x10000038 0;"
    /bin/sleep 0.5
    expect "RSR not cleared before the launcher started" eq "$(regwrites)" "0x10000038 0x5a5a;0x10000034 0;0x10000038 0;"
    booted
    expect "RSR cleared by the waiter after it" until_ok rsr_cleared
    finish ps_rsr_late
}

t_ps_nodata() {
    psroot ps_nodata
    stub ubiattach 'exit 1'
    regs 0x00000002 0x00000000
    psfile console-ramoops-0 'c\n'
    psfile pmsg-ramoops-0 '9.0 devtest tap start\n'
    panic_rec
    psboot
    expect "exit 0" eq "$rc" 0
    expect "armed no (nodata)" eq "$(ps armed)" "no (nodata)"
    expect "no counter" eq "$(strike)" missing
    expect "no record" eq "$(ps record)" none
    expect "the dmesg record kept for the next boot" test -s "$root/sys/fs/pstore/dmesg-ramoops-0"
    expect "pmsg kept" test -s "$root/sys/fs/pstore/pmsg-ramoops-0"
    expect "no petter" unpetted
    expect "no softlockup panic" eq "$(kv softlockup_panic)" ""
    finish ps_nodata
}

t_ps_readonly() {
    psroot ps_readonly
    regs 0x00000002 0x00000000
    panic_rec
    psfile pmsg-ramoops-0 '9.0 devtest tap start\n'
    boot
    chmod 555 "$root/usr/data/funeos"
    pstore
    chmod 755 "$root/usr/data/funeos"
    expect "exit 0" eq "$rc" 0
    expect "armed no" eq "$(ps armed)" "no (readback)"
    expect "no record" eq "$(ps record)" none
    expect "logged" kmsg "panic: record not written"
    expect "the dmesg record kept" test -s "$root/sys/fs/pstore/dmesg-ramoops-0"
    expect "pmsg kept" test -s "$root/sys/fs/pstore/pmsg-ramoops-0"
    expect "no petter" unpetted
    finish ps_readonly
}

t_ps_readback() {
    psroot ps_readback
    stub cat 'case "$1" in */kstrike) echo 7 ;; *) exec busybox cat "$@" ;; esac'
    psboot
    expect "the counter written" eq "$(cat "$root/usr/data/funeos/kstrike")" 0
    expect "a readback that differs: armed no" eq "$(ps armed)" "no (readback)"
    expect "no petter" unpetted
    finish ps_readback
}

t_ps_strikes() {
    psroot ps_strikes
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/kstrike"
    regs 0x00000000 0x00001A1A
    psboot
    expect "kind recovery" eq "$(ps kind)" recovery
    expect "strikes 2 kept" eq "$(strike)" 2
    expect "armed no (strikes 2)" eq "$(ps armed)" "no (strikes 2)"
    expect "no petter" unpetted
    expect "no softlockup panic" eq "$(kv softlockup_panic)" ""
    expect "kmsg" kmsg "funeos-pstore: recovery, armed no (strikes 2)"
    expect "wdt none" eq "$(ps wdt)" none
    finish ps_strikes
}

t_ps_strike_add() {
    psroot ps_strike_add
    mkdir -p "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kstrike"
    regs 0x00000002 0x00000000
    psboot
    expect "a wdt boot adds one" eq "$(strike)" 2
    expect "two disarm" eq "$(ps armed)" "no (strikes 2)"
    expect "the record still made" eq "$(ps record)" k000001
    finish ps_strike_add
}

t_ps_strike_clear() {
    psroot ps_strike_clear
    boot
    mkdir -p "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kstrike"
    stub sleep 'exit 0'
    echo "1799.90 1700.00" > "$root/proc/uptime"
    pstore wait
    expect "the waiter sleeps the rest of the 1800 s" called "sleep 1"
    expect "kept before 1800 s" eq "$(strike)" 1
    echo "1800.10 1700.00" > "$root/proc/uptime"
    pstore wait
    expect "cleared at 1800 s" eq "$(strike)" 0
    finish ps_strike_clear
}

t_ps_strike_clear_unarmed() {
    psroot ps_strike_clear_unarmed
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/kstrike"
    regs 0x00000000 0x00001A1A
    psboot
    expect "unarmed" eq "$(ps armed)" "no (strikes 2)"
    echo "1800.50 1700.00" > "$root/proc/uptime"
    pstore wait
    expect "the waiter clears on an unarmed boot" eq "$(strike)" 0
    psboot
    expect "the next boot arms" eq "$(ps armed)" yes
    finish ps_strike_clear_unarmed
}

t_ps_strike_clear_poweron() {
    psroot ps_strike_clear_poweron
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/kstrike"
    regs 0x00000001 0x00000000
    psboot
    expect "a power on clears" eq "$(strike)" 0
    expect "and arms" eq "$(ps armed)" yes
    echo 2 > "$root/usr/data/funeos/kstrike"
    regs 0x00000002 0x00003535
    psboot
    expect "a reboot clears" eq "$(strike)" 0
    expect "and arms again" eq "$(ps armed)" yes
    finish ps_strike_clear_poweron
}

t_ps_wdt_missing() {
    psroot ps_wdt_missing
    rm -f "$root/usr/bin/funeos-wdt"
    psboot
    expect "armed yes" eq "$(ps armed)" yes
    expect "wdt missing" until_ok wdt_is missing
    expect "softlockup panic armed" eq "$(kv softlockup_panic)" 1
    expect "no petter" unpetted
    finish ps_wdt_missing
}

t_ps_flags() {
    psroot ps_flags
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nopstorearm"
    regs 0x00000002 0x00000000
    psboot
    expect "nopstorearm: armed no (flag)" eq "$(ps armed)" "no (flag)"
    expect "nopstorearm: still collected" eq "$(ps record)" k000001
    expect "nopstorearm: no petter" unpetted
    expect "nopstorearm: no softlockup panic" eq "$(kv softlockup_panic)" ""
    rm -f "$root/usr/data/funeos/dev/nopstorearm"
    : > "$root/usr/data/funeos/dev/nowdt"
    regs 0x00000001 0x00000000
    psboot
    expect "nowdt: armed yes" eq "$(ps armed)" yes
    expect "nowdt: wdt off" until_ok wdt_is off
    expect "nowdt: softlockup panic armed" eq "$(kv softlockup_panic)" 1
    expect "nowdt: no petter" unpetted
    finish ps_flags
}

t_ps_nomount() {
    psroot ps_nomount
    echo 1 > "$root/ev/rc.pstore"
    regs 0x00000002 0x00000000
    psfile console-ramoops-0 'c\n'
    psboot
    expect "exit 0" eq "$rc" 0
    expect "pstore none" eq "$(ps pstore)" none
    expect "classified from the registers" eq "$(ps kind)" wdt
    expect "no record" eq "$(ps record)" none
    expect "strike counted" eq "$(strike)" 1
    expect "arming goes on" eq "$(ps armed)" yes
    expect "logged" kmsg "funeos-pstore: pstore not mounted"
    finish ps_nomount
}

t_ps_tmp() {
    psroot ps_tmp
    mkdir -p "$root/usr/data/funeos/kcrash/.tmp"
    echo half > "$root/usr/data/funeos/kcrash/.tmp/console-ramoops-0"
    regs 0x00000002 0x00000000
    psboot
    expect "state file" test -s "$root/tmp/funeos-pstore-state"
    expect "no state .tmp" test ! -e "$root/tmp/funeos-pstore-state.tmp"
    expect "no kstrike .tmp" test ! -e "$root/usr/data/funeos/kstrike.tmp"
    expect "a cut record dir does not linger" test ! -e "$root/usr/data/funeos/kcrash/.tmp"
    expect "the new record has no stale file" test ! -e "$root/usr/data/funeos/kcrash/k000001/console-ramoops-0"
    finish ps_tmp
}

psrun() {
    rm -f "$root/tmp/funeos/funeos-wdt.pid"
    "$root/run/$1" &
    p=$!
    until_ok test -s "$root/tmp/funeos/funeos-wdt.pid"
}

t_ps_stop() {
    local p n
    psroot ps_stop
    mkdir -p "$root/run"
    for n in funeos-wdt funeos-wdt2 other; do
        printf '#!/bin/bash\necho $$ > "%s"\nwhile :; do sleep 1 & wait $!; done\n' "$root/tmp/funeos/funeos-wdt.pid" \
            > "$root/run/$n"
        chmod 755 "$root/run/$n"
    done
    expect "the petter wrote its pid" psrun funeos-wdt
    pstore stop
    expect "exit 0" eq "$rc" 0
    expect "stop TERMs the petter" until_ok eval "! kill -0 $p 2> /dev/null"
    expect "funeos-wdt2 wrote its pid" psrun funeos-wdt2
    pstore stop
    expect "a name that only starts with funeos-wdt is left alone" kill -0 "$p"
    kill "$p"
    expect "other wrote its pid" psrun other
    pstore stop
    expect "a pid that is not the petter is left alone" kill -0 "$p"
    kill "$p"
    finish ps_stop
}


t_ps_unknown_strike() {
    psroot ps_unknown_strike
    regs 0x00000000 0x00000000
    psboot
    expect "kind unknown" eq "$(ps kind)" unknown
    expect "an unknown reset is a strike" eq "$(strike)" 1
    regs 0x00000000 0x00000000
    psboot
    expect "two unknown resets disarm" eq "$(ps armed)" "no (strikes 2)"
    finish ps_unknown_strike
}

t_ps_por_sticky() {
    local v
    psroot ps_por_sticky
    for v in 0x00000005 0x00000009; do
        mkdir -p "$root/usr/data/funeos"
        echo 0 > "$root/usr/data/funeos/kstrike"
        regs $v 0x00000000
        psboot
        expect "$v: not poweron" eq "$(ps kind)" unknown
        expect "$v: a strike" eq "$(strike)" 1
    done
    regs 0x00000003 0x00000000
    psboot
    expect "the power on bit with the watchdog bit: wdt" eq "$(ps kind)" wdt
    finish ps_por_sticky
}

t_ps_nobackend() {
    psroot ps_nobackend
    rm -f "$root/dev/pmsg0"
    mkdir -p "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kstrike"
    regs 0x00000002 0x00003535
    psboot
    expect "kind reboot" eq "$(ps kind)" reboot
    expect "a reboot with no backend keeps the strikes" eq "$(strike)" 1
    expect "armed yes, no backend" eq "$(ps armed)" "yes, no backend"
    expect "no softlockup panic" eq "$(kv softlockup_panic)" ""
    expect "the petter still started" petted
    regs 0x00000001 0x00000000
    psboot
    expect "a power on still clears" eq "$(strike)" 0
    : > "$root/dev/pmsg0"
    echo 1 > "$root/usr/data/funeos/kstrike"
    regs 0x00000002 0x00003535
    psboot
    expect "with the backend a reboot clears" eq "$(strike)" 0
    expect "and arms the lockup panic" eq "$(kv softlockup_panic)" 1
    finish ps_nobackend
}

t_ps_stale() {
    psroot ps_stale
    stub cp 'case "$1" in */sys/fs/pstore/*) exit 1 ;; *) exec busybox cp "$@" ;; esac'
    regs 0x00000002 0x00003535
    panic_rec
    psboot
    expect "kind panic" eq "$(ps kind)" panic
    expect "no record written" eq "$(ps record)" none
    expect "the dmesg file kept" test -s "$root/sys/fs/pstore/dmesg-ramoops-0"
    expect "strike 1" eq "$(strike)" 1
    regs 0x00000001 0x00000000
    psboot
    expect "a kept dmesg file does not classify again" eq "$(ps kind)" poweron
    expect "no second strike" eq "$(strike)" 0
    psfile dmesg-ramoops-1 'Panic#2 Part1\n<0>[ 3.0] Kernel panic - not syncing: again\n'
    regs 0x00000002 0x00003535
    psboot
    expect "a new dmesg file classifies" eq "$(ps kind)" panic
    finish ps_stale
}

t_ps_nomount_panic() {
    psroot ps_nomount_panic
    mkdir -p "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kstrike"
    echo 1 > "$root/ev/rc.pstore"
    regs 0x00000002 0x00003535
    panic_rec
    psboot
    expect "pstore none" eq "$(ps pstore)" none
    expect "the signature reads reboot" eq "$(ps kind)" reboot
    expect "a reboot with pstore unmounted keeps the strikes" eq "$(strike)" 1
    regs 0x00000002 0x00003535
    psboot
    expect "still kept on the next boot" eq "$(strike)" 1
    finish ps_nomount_panic
}

t_ps_enc_record() {
    psroot ps_enc_record
    mkdir -p "$root/usr/data/funeos"
    echo 1 > "$root/usr/data/funeos/kstrike"
    regs 0x00000002 0x00003535
    psfile dmesg-ramoops-0.enc.z 'enc\n'
    psboot
    expect "a new record with no known header: unknown" eq "$(ps kind)" unknown
    expect "one strike" eq "$(strike)" 2
    expect "the record kept" eq "$(ps record)" k000001
    expect "the file in it" test -s "$root/usr/data/funeos/kcrash/k000001/dmesg-ramoops-0.enc.z"
    expect "disarmed at two" eq "$(ps armed)" "no (strikes 2)"
    regs 0x00000002 0x00003535
    psboot
    expect "the kept file does not classify again" eq "$(ps kind)" reboot
    finish ps_enc_record
}

t_ps_wrap() {
    psroot ps_wrap
    mkdir -p "$root/usr/data/funeos/kcrash/k999998" "$root/usr/data/funeos/kcrash/k999999"
    regs 0x00000002 0x00000000
    psboot
    expect "past k999999 the sequence starts again" eq "$(kc)" "k000001 "
    regs 0x00000002 0x00000000
    psboot
    expect "and goes on" eq "$(kc)" "k000001 k000002 "
    finish ps_wrap
}


t_ps_wdt_late() {
    psroot ps_wdt_late
    stub sleep '/bin/sleep 0.02'
    rm -f "$root/tmp/funeos/funeos.booted"
    psboot
    expect "armed" eq "$(ps armed)" yes
    expect "the petter waits for the launcher" eq "$(ps wdt)" waiting
    /bin/sleep 0.5
    expect "no petter before adbd" eval '! called funeos-wdt'
    booted
    expect "the petter after the launcher started" petted
    expect "the ADB window first" eval 'grep -n "^sleep 60$\|^funeos-wdt" "$root/ev/calls" | head -n 1 | grep -q "sleep 60"'
    expect "state started" until_ok wdt_is started
    expect "kmsg" until_ok kmsg "funeos-pstore: wdt started"
    finish ps_wdt_late
}

t_ps_wdt_window() {
    psroot ps_wdt_window
    stub sleep '[ "$1" = 60 ] && mkdir -p "$FUNEOS_ROOT/usr/data/funeos/dev" && : > "$FUNEOS_ROOT/usr/data/funeos/dev/nowdt"; exit 0'
    psboot
    expect "nowdt set over ADB in the window: no petter" until_ok wdt_is off
    expect "no petter" unpetted
    finish ps_wdt_window
}


t_ps_wdt_stop_window() {
    psroot ps_wdt_stop_window
    stub sleep '[ "$1" = 60 ] && sh "$FUNEOS_ROOT/etc/init.d/S10z_funeos_pstore" stop; exit 0'
    psboot
    expect "rcK in the window cancels the start" until_ok wdt_is stopped
    expect "no petter" unpetted
    finish ps_wdt_stop_window
}

t_ps_wdt_poweroff() {
    psroot ps_wdt_poweroff
    stub sleep '[ "$1" = 60 ] && : > "$FUNEOS_ROOT/tmp/funeos/funeos.poweroff"; exit 0'
    psboot
    /bin/sleep 0.5
    expect "a power off mark in the window: no petter" unpetted
    expect "wdt stopped" until_ok wdt_is stopped
    finish ps_wdt_poweroff
}

t_ps_wdt_failed() {
    psroot ps_wdt_failed
    printf '#!/bin/sh\necho "funeos-wdt $*" >> "$FUNEOS_ROOT/ev/calls"\n' > "$root/usr/bin/funeos-wdt"
    psboot
    expect "no pidfile: wdt start failed" until_ok wdt_is "start failed"
    expect "kmsg" until_ok kmsg "funeos-pstore: wdt start failed"
    finish ps_wdt_failed
}

t_ps_wdt_started() {
    psroot ps_wdt_started
    psboot
    expect "started once the pidfile is there" until_ok wdt_is started
    expect "the pidfile" test -s "$root/tmp/funeos/funeos-wdt.pid"
    finish ps_wdt_started
}

tests=$(declare -F | awk '{print $3}' | grep '^t_' | sed 's/^t_//')
[[ $# -gt 0 ]] && tests="$*"
mkdir -p "$repo/bench/out"
base=$(mktemp -d "$repo/bench/out/boot.XXXXXX") || exit 1
mkdir -p "$base/results"
for t in $tests; do
    (fails=(); "t_$t") > "$base/$t.log" 2>&1 &
done
wait
pass=0
fail=0
for t in $tests; do
    if [[ -f $base/results/$t ]]; then
        cat "$base/results/$t"
        grep -q '^PASS' "$base/results/$t" && pass=$((pass + 1)) || fail=$((fail + 1))
    else
        echo "FAIL $t: no result, see $base/$t.log"
        fail=$((fail + 1))
    fi
done
echo "boot-test: $pass passed, $fail failed"
((fail == 0)) || { echo "boot-test: roots and logs kept in $base"; exit 1; }
rm -rf "$base"
