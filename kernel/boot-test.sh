#!/usr/bin/env bash
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
init=$here/rootfs/etc/init.d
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
    expect "the data dir made" test -d "$root/usr/data/funeos"
    expect "no kboot written" eq "$(kboot)" missing
    expect "data mounted" eq "$(state data)" mounted
    expect "zram on" eq "$(state zram)" yes
    expect "cpufreq on" eq "$(state cpufreq)" yes
    expect "kernel id" eq "$(state tree)" abc123
    expect "sets" eq "$(state sets)" base
    expect "no other line" eq "$(cut -d' ' -f1 "$root/tmp/funeos-kernel-state" | paste -sd' ')" "tree sets data zram cpufreq"
    expect "no erase" eval '! called flash_erase'
    finish first_boot
}

v1mods=(soc_fb.sh lcd_st7789_8080_8bit.sh soc_aic.sh sa_sound_hbc3000.sh codec_cs43198_dual.sh x1600_tempotec_v1_sound_card.sh)
r1mods=(soc_fb.sh lcd_lg35583.sh sa_earpods_adc.sh soc_aic.sh codec_cs43131.sh x1600_hiby_r1_sound_card.sh)
carried=(kboot kboot.tmp mscfail mscfail.tmp codecfail codecfail.tmp codecfail.pend codecfail.was codecfail.was.tmp
    codechang codechang.tmp codechang.seen codechang.seen.tmp remotefail remotefail.tmp remotefail.pend remotehang
    remotehang.tmp dev/kvendor dev/nomsc dev/nocodec dev/noremote dev/remotefailtest)

v1root() {
    local m
    mkroot "$1"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic audio-core audio-card\n' > "$root/etc/funeos-kernel"
    for m in "${v1mods[@]}"; do
        cp "$here/rootfs/module_driver/$m" "$root/module_driver/"
    done
    mkdir -p "$root/usr/data/funeos/dev"
}

loads() {
    local m
    : > "$root/ev/calls"
    for m in "$@"; do
        (cd "$root/module_driver" && run "$m")
    done
    grep '^insmod ' "$root/ev/calls" | cut -d' ' -f2 | paste -sd' '
}

ours() {
    expect "$1: no kboot or vendor line" eval '! grep -q "^kboot \|^vendor " "$root/tmp/funeos-kernel-state"'
    expect "$1: zram yes" eq "$(state zram)" yes
    expect "$1: cpufreq yes" eq "$(state cpufreq)" yes
    expect "$1: our modules" eq "$(loads "${v1mods[@]}")" "${v1mods[*]//.sh/.ko}"
    : > "$root/ev/calls"
    run "$init/S13_funeos_cpufreq" start
    expect "$1: v1_cpufreq" called "insmod $root/module_driver/v1_cpufreq.ko"
}

kboot_case() {
    v1root "$1"
    echo "$2" > "$root/usr/data/funeos/kboot"
    echo "$2" > "$root/usr/data/funeos/kboot.tmp"
    boot
    expect "exit 0" eq "$rc" 0
    expect "data mounted" eq "$(state data)" mounted
    expect "kboot $2: removed" eq "$(kboot)" missing
    expect "kboot $2: no temp left" test ! -e "$root/usr/data/funeos/kboot.tmp"
    expect "kboot $2: no module_driver/vendor/" test ! -e "$root/module_driver/vendor"
    ours "kboot $2"
    finish "$1"
}
t_kboot_0() { kboot_case kboot_0 0; }
t_kboot_2() { kboot_case kboot_2 2; }
t_kboot_7() { kboot_case kboot_7 7; }

t_kvendor() {
    v1root kvendor
    : > "$root/usr/data/funeos/dev/kvendor"
    boot
    expect "exit 0" eq "$rc" 0
    expect "kvendor: removed" test ! -e "$root/usr/data/funeos/dev/kvendor"
    ours kvendor
    finish kvendor
}

t_carried() {
    local x left=
    mkroot carried
    mkdir -p "$root/usr/data/funeos/dev"
    for x in "${carried[@]}"; do
        echo 2 > "$root/usr/data/funeos/$x"
    done
    echo garbage > "$root/usr/data/funeos/kboot"
    echo 1 > "$root/usr/data/funeos/kstrike"
    : > "$root/usr/data/funeos/dev/log"
    echo 'volume=60' > "$root/usr/data/funeos/settings.ini"
    boot
    expect "exit 0" eq "$rc" 0
    for x in "${carried[@]}"; do
        [[ -e $root/usr/data/funeos/$x ]] && left+=" $x"
    done
    expect "every carried file removed:$left" eq "$left" ""
    expect "kstrike kept" eq "$(cat "$root/usr/data/funeos/kstrike")" 1
    expect "dev/log kept" test -e "$root/usr/data/funeos/dev/log"
    expect "settings kept" eq "$(cat "$root/usr/data/funeos/settings.ini")" volume=60
    boot
    expect "a second boot exit 0" eq "$rc" 0
    expect "a second boot keeps the rest" eq "$(cat "$root/usr/data/funeos/kstrike")" 1
    finish carried
}

t_flags() {
    local f
    mkroot flags
    mkdir -p "$root/usr/data/funeos/dev"
    for f in nozram nocpufreq; do
        rm -f "${root:?}"/usr/data/funeos/dev/*
        : > "$root/usr/data/funeos/dev/$f"
        : > "$root/proc/mounts"
        boot
        expect "$f zram" eq "$(state zram)" "$([[ $f == nozram ]] && echo no || echo yes)"
        expect "$f cpufreq" eq "$(state cpufreq)" "$([[ $f == nocpufreq ]] && echo no || echo yes)"
        expect "$f kept" test -e "$root/usr/data/funeos/dev/$f"
    done
    finish flags
}

t_attach_fails() {
    mkroot attach_fails
    stub ubiattach 'exit 1'
    boot
    expect "exit 0" eq "$rc" 0
    expect "data failed" eq "$(state data)" failed
    expect "zram on" eq "$(state zram)" yes
    expect "cpufreq on" eq "$(state cpufreq)" yes
    expect "not mounted" eq "$(cat "$root/proc/mounts")" ""
    expect "no mount call" eval '! called mount'
    expect "no erase" eval '! called flash_erase'
    expect "no kboot" eq "$(kboot)" missing
    finish attach_fails
}

t_mount_fails() {
    v1root mount_fails
    stub mount 'exit 255'
    echo 2 > "$root/usr/data/funeos/kboot"
    boot
    expect "exit 0" eq "$rc" 0
    expect "data failed" eq "$(state data)" failed
    expect "no erase" eval '! called flash_erase'
    ours "mount fails"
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
    expect "the carried kboot removed" eq "$(kboot)" missing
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
    expect "exit 0 with no /etc/funeos-kernel" eq "$rc" 0
    expect "no /etc/funeos-kernel: the retry" called "ubiattach -m 6 -d 1"
    expect "no /etc/funeos-kernel: no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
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
    expect "no zram without S22" eq "$(state zram)" no
    expect "no cpufreq without the module" eq "$(state cpufreq)" no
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
    expect "no stock mount_ubifs.sh" eval '! called mount_ubifs.sh'
    expect "no erase" eval '! called flash_erase'
    expect "logged" kmsg "mounted on the retry"
    finish s21_retry_mounts
}

booted() {
    : > "$root/tmp/funeos/funeos.booted"
    printf '5.00\nsoc_aic.sh 0\ncywdhd.sh 0\nmac 0\n' > "$root/tmp/funeos/funeos.late"
}

t_s13() {
    mkroot s13
    boot
    stub setsid 'exit 0'
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "loads v1_cpufreq" called "insmod $root/module_driver/v1_cpufreq.ko"
    expect "no waiter" eval '! called setsid'
    expect "no kboot written" eq "$(kboot)" missing
    finish s13
}

t_s13_nolate() {
    local c=sys/devices/system/cpu/cpu0/cpufreq
    mkroot s13_nolate
    boot
    echo performance > "$root/$c/scaling_governor"
    : > "$root/tmp/funeos/funeos.booted"
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "no late stage: the governor left as it is" eq "$(cat "$root/$c/scaling_governor")" performance
    finish s13_nolate
}

t_s13_late() {
    local c=sys/devices/system/cpu/cpu0/cpufreq g=sys/devices/system/cpu/cpufreq/ondemand
    mkroot s13_late
    boot
    echo performance > "$root/$c/scaling_governor"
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

t_s13_off() {
    mkroot s13_off
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nocpufreq"
    boot
    run "$init/S13_funeos_cpufreq" start
    expect "exit 0" eq "$?" 0
    expect "no insmod" eval '! called insmod'
    finish s13_off
}

t_s13_nostate() {
    mkroot s13_nostate
    run "$init/S13_funeos_cpufreq" start
    expect "no state exit 0" eq "$?" 0
    expect "no state no insmod" eval '! called insmod'
    finish s13_nostate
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

t_msc_load() {
    mkroot msc_load
    cp "$here/rootfs/module_driver/soc_msc.sh" "$root/module_driver/"
    mkdir -p "$root/usr/data/funeos/dev"
    echo 2 > "$root/usr/data/funeos/mscfail"
    : > "$root/usr/data/funeos/dev/nomsc"
    boot
    expect "mscfail removed" test ! -e "$root/usr/data/funeos/mscfail"
    expect "nomsc removed" test ! -e "$root/usr/data/funeos/dev/nomsc"
    expect "no msc line" eq "$(state msc)" ""
    expect "the open module" eq "$(loads soc_msc.sh)" soc_msc.ko
    expect "stock params" called "insmod soc_msc.ko wifi_power_on=-1"
    expect "PA13" grep -q " msc1_pwr=PA13 msc1_pwr_enable_level=1 " "$root/ev/calls"
    rm -f "$root/tmp/funeos-kernel-state"
    expect "no state: the open module" eq "$(loads soc_msc.sh)" soc_msc.ko
    finish msc_load
}

msc_stock() {
    mkroot "$1"
    cp "$2" "$root/module_driver/soc_msc.sh"
    mkdir -p "$root/usr/data/funeos/dev"
    echo 2 > "$root/usr/data/funeos/mscfail"
    : > "$root/usr/data/funeos/dev/nomsc"
    boot
    expect "exit 0" eq "$rc" 0
    expect "mscfail removed" test ! -e "$root/usr/data/funeos/mscfail"
    expect "nomsc removed" test ! -e "$root/usr/data/funeos/dev/nomsc"
    expect "no msc line" eq "$(state msc)" ""
    expect "the image's soc_msc.ko" eq "$(loads soc_msc.sh)" soc_msc.ko
    expect "the stock values" grep -q " msc1_pwr=$3 msc1_pwr_enable_level=1 " "$root/ev/calls"
    rm -f "$root/tmp/funeos-kernel-state"
    expect "no state: the image's soc_msc.ko" eq "$(loads soc_msc.sh)" soc_msc.ko
    finish "$1"
}
t_v1_msc_stock() { msc_stock v1_msc_stock "$repo/work/tempotec-v1/rootfs/module_driver/soc_msc.sh" PA13; }
t_r1_msc_stock() { msc_stock r1_msc_stock "${FUNEOS_R1_UNPACK:-$repo/work/hiby-r1}/rootfs/module_driver/soc_msc.sh" PC25; }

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
    expect "moved before the carried files go: kboot removed" eq "$(kboot)" missing
    expect "files kept" eq "$(sums "$root/usr/data/funeos")" "$want"
    expect "marker" marked
    expect "no /data/flatdap left" nolink
    expect "no kmsg" test ! -e "$root/dev/kmsg"
    boot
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
    expect "the carried kboot removed on the retry" eq "$(kboot)" missing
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
    expect "slip: a stray dir" test -d "$root/usr/data/funeos" -a ! -e "$root/usr/data/funeos/.funeos-dir"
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
    expect "first boot: the data dir made" test -d "$root/usr/data/funeos"
    echo '{"track":4}' > "$root/usr/data/funeos/state.json"
    echo 2 > "$root/usr/data/funeos/kboot"
    mv "$root/usr/data/funeos" "$root/usr/data/funeos.old"
    mkdir "$root/usr/data/funeos.new"
    echo '{"track":9}' > "$root/usr/data/funeos.new/state.json"
    : > "$root/proc/mounts"
    boot
    expect "exit 0" eq "$rc" 0
    expect "a cut between the renames: the old copy back before the carried files go" eq "$(kboot)" missing
    expect "the old files kept" eq "$(cat "$root/usr/data/funeos/state.json" 2> /dev/null)" '{"track":4}'
    expect "no old copy or stage left" test ! -e "$root/usr/data/funeos.old" -a ! -e "$root/usr/data/funeos.new"
    expect "the stage removed" nogone
    expect "logged" kmsg "funeos-data: datafw: journal: the old copy put back"
    expect "marker, no link" eval 'marked && nolink'
    mkdir "$root/usr/data/funeos.new"
    echo '{"track":9}' > "$root/usr/data/funeos.new/state.json"
    : > "$root/usr/data/funeos.new/.complete"
    echo 2 > "$root/usr/data/funeos.new/kboot"
    mv "$root/usr/data/funeos" "$root/usr/data/funeos.old"
    : > "$root/proc/mounts"
    boot
    expect "a cut after the stage was complete: the restored copy in place" eq \
        "$(cat "$root/usr/data/funeos/state.json" 2> /dev/null)" '{"track":9}'
    expect "the restored copy in place before the carried files go" eq "$(kboot)" missing
    expect "no .complete, no old copy" test ! -e "$root/usr/data/funeos/.complete" -a ! -e "$root/usr/data/funeos.old"
    finish data_journal
}

t_data_journal_both() {
    mkroot data_journal_both
    dfw_in
    boot
    mkdir "$root/usr/data/funeos.old"
    echo old > "$root/usr/data/funeos.old/settings.ini"
    echo 2 > "$root/usr/data/funeos.old/kboot"
    echo 2 > "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
    expect "exit 0" eq "$rc" 0
    expect "two copies: both kept, the live dir swept" eq \
        "$(cat "$root/usr/data/funeos.old/settings.ini" "$root/usr/data/funeos.old/kboot" 2> /dev/null | paste -sd/)/$(kboot)" old/2/missing
    expect "logged" kmsg "funeos-data: datafw: journal: two copies kept"
    rm -rf "${root:?}/usr/libexec"
    rm -f "$root/dev/kmsg"
    echo 2 > "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
    expect "no helper in the image: S35 as before" eq "$rc/$(kboot)" 0/missing
    expect "no helper: no journal line" test ! -e "$root/dev/kmsg"
    finish data_journal_both
}

r1root() {
    mkroot "$1"
    rm -f "$root/etc/init.d/S22_funeos_zram" "$root/module_driver/v1_cpufreq.ko"
    printf 'tree abc123\nxImage 0f stock\nmodule soc_fb.ko 1d\nsets kernel fb\n' > "$root/etc/funeos-kernel"
}

t_r1_state() {
    r1root r1_state
    mkdir -p "$root/usr/data/funeos/dev"
    echo 2 > "$root/usr/data/funeos/kboot"
    : > "$root/usr/data/funeos/dev/kvendor"
    boot
    expect "exit 0" eq "$rc" 0
    expect "the carried kboot removed" eq "$(kboot)" missing
    expect "kvendor removed" test ! -e "$root/usr/data/funeos/dev/kvendor"
    expect "no zram" eq "$(state zram)" no
    expect "no cpufreq" eq "$(state cpufreq)" no
    expect "sets kernel fb" eq "$(state sets)" "kernel fb"
    expect "kernel id" eq "$(state tree)" abc123
    expect "no other line" eq "$(cut -d' ' -f1 "$root/tmp/funeos-kernel-state" | paste -sd' ')" "tree sets data zram cpufreq"
    run "$init/S13_funeos_cpufreq" start
    expect "S13 exit 0" eq "$?" 0
    expect "no insmod from S13" eval '! called insmod'
    finish r1_state
}

t_r1_base() {
    r1root r1_base
    cp "$init/S22_funeos_zram" "$root/etc/init.d/"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nsets kernel base fb\n' > "$root/etc/funeos-kernel"
    boot
    expect "exit 0" eq "$rc" 0
    expect "zram yes" eq "$(state zram)" yes
    expect "base without the cpufreq set: cpufreq no" eq "$(state cpufreq)" no
    expect "sets kernel base fb" eq "$(state sets)" "kernel base fb"
    run "$init/S13_funeos_cpufreq" start
    expect "S13 exit 0" eq "$?" 0
    expect "no insmod from S13" eval '! called insmod'
    : > "$root/module_driver/v1_cpufreq.ko"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nmodule v1_cpufreq.ko 2e\nsets kernel base cpufreq fb\n' > "$root/etc/funeos-kernel"
    : > "$root/proc/mounts"
    boot
    expect "cpufreq set: cpufreq yes" eq "$(state cpufreq)" yes
    expect "cpufreq set: zram yes" eq "$(state zram)" yes
    echo 2 > "$root/usr/data/funeos/kboot"
    : > "$root/proc/mounts"
    boot
    expect "a carried kboot 2: zram yes" eq "$(state zram)" yes
    expect "a carried kboot 2: cpufreq yes" eq "$(state cpufreq)" yes
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nozram"
    : > "$root/proc/mounts"
    boot
    expect "nozram zram no" eq "$(state zram)" no
    expect "nozram cpufreq yes" eq "$(state cpufreq)" yes
    rm -f "$root/usr/data/funeos/dev/nozram"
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
    cp "$here/rootfs/module_driver/soc_aic.sh" "$root/module_driver/"
    : > "$root/module_driver/soc_aic.ko"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nmodule soc_fb.ko 1d\nmodule soc_aic.ko 3f\nsets kernel base fb aic\n' > "$root/etc/funeos-kernel"
    mkdir -p "$root/usr/data/funeos"
    echo 2 > "$root/usr/data/funeos/kboot"
    boot
    expect "exit 0" eq "$rc" 0
    expect "sets kernel base fb aic" eq "$(state sets)" "kernel base fb aic"
    expect "a carried kboot 2: removed" eq "$(kboot)" missing
    expect "a carried kboot 2: zram yes" eq "$(state zram)" yes
    expect "cpufreq no" eq "$(state cpufreq)" no
    expect "a carried kboot 2: soc_aic.sh loads the open module" eq "$(loads soc_aic.sh)" soc_aic.ko
    finish r1_default
}

t_r1_msc_load() {
    r1root r1_msc_load
    cp "$here/boards/r1/rootfs/module_driver/soc_msc.sh" "$root/module_driver/"
    mkdir -p "$root/usr/data/funeos/dev"
    echo 2 > "$root/usr/data/funeos/mscfail"
    : > "$root/usr/data/funeos/dev/nomsc"
    boot
    expect "mscfail removed" test ! -e "$root/usr/data/funeos/mscfail"
    expect "nomsc removed" test ! -e "$root/usr/data/funeos/dev/nomsc"
    expect "the open module" eq "$(loads soc_msc.sh)" soc_msc.ko
    expect "open load PC25" grep -q " msc1_pwr=PC25 msc1_pwr_enable_level=1 " "$root/ev/calls"
    expect "open load no PA13" eval '! grep -q PA13 "$root/ev/calls"'
    finish r1_msc_load
}

t_v1_lcd() {
    local panel='insmod lcd_st7789_8080_8bit.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PB05 gpio_lcd_cs=PB04 gpio_lcd_rd=PA24 lcd_regulator_name=bldo1 lcd_regulator_name1=bldo2'
    mkroot v1_lcd
    cp "$here/rootfs/module_driver/lcd_st7789_8080_8bit.sh" "$root/module_driver/"
    mkdir -p "$root/sys/module/soc_fb/parameters"
    : > "$root/sys/module/soc_fb/parameters/band"
    stub rmmod 'exit 0'
    (cd "$root/module_driver" && run lcd_st7789_8080_8bit.sh)
    expect "no fb0 on the open soc_fb: exit 0" eq "$?" 0
    expect "no fb0 on the open soc_fb: the panel once, no rmmod" eq "$(cat "$root/ev/calls")" "$panel"
    stub insmod 'exit 1'
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run lcd_st7789_8080_8bit.sh)
    expect "the panel insmod fails: its rc" eq "$?" 1
    expect "the panel insmod fails: no stock soc_fb" eq "$(grep -E '^(insmod|rmmod) ' "$root/ev/calls" | cut -d' ' -f1,2)" "insmod lcd_st7789_8080_8bit.ko"
    finish v1_lcd
}

lcd() {
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh")
    rc=$?
    grep -v '^sleep ' "$root/ev/calls" > "$root/ev/lcd"
}

t_r1_lcd() {
    local panel='insmod lcd_lg35583.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PA31 gpio_spi_cs=PA30 gpio_spi_sck=PA00 gpio_spi_mosi=PA01 spi_bus_num=5 vcc_regulator_name=bldo1 vccio_regulator_name=bldo2'
    local open=sys/module/soc_fb/parameters
    r1root r1_lcd
    stub rmmod 'exit 0'
    stub insmod 'case "$1" in lcd_lg35583.ko) mkdir -p "$FUNEOS_ROOT/sys/class/graphics/fb0" ;; esac'
    mkdir -p "$root/$open"
    : > "$root/$open/funeos"
    lcd
    expect "panel up exit 0" eq "$rc" 0
    expect "panel up: one insmod" eq "$(cat "$root/ev/lcd")" "$panel"
    rm -rf "$root/sys/class/graphics"
    stub insmod 'exit 0'
    lcd
    expect "no fb0 on the open soc_fb: exit 0" eq "$rc" 0
    expect "no fb0 on the open soc_fb: the panel once, no rmmod" eq "$(cat "$root/ev/lcd")" "$panel"
    finish r1_lcd
}

t_r1_socfb() {
    local p='lcd_is_inited=0 frame_num=2 pan_display_sync=1'
    r1root r1_socfb
    cp "$here/rootfs/module_driver/soc_fb.sh" "$root/module_driver/"
    socfb() {
        : > "$root/ev/calls"
        (cd "$root/module_driver" && run soc_fb.sh)
        rc=$?
    }
    socfb
    expect "open insmod exit 0" eq "$rc" 0
    expect "open insmod: the open module only" eq "$(cat "$root/ev/calls")" "insmod soc_fb.ko $p"
    stub insmod '[ "$1" != soc_fb.ko ]'
    socfb
    expect "open insmod fails: its rc" eq "$rc" 1
    expect "open insmod fails: no stock module after it" eq "$(cat "$root/ev/calls")" "insmod soc_fb.ko $p"
    finish r1_socfb
}

codecroot() {
    r1root "$1"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic codec\n' > "$root/etc/funeos-kernel"
    cp "$r1mod/codec_cs43131.sh" "$r1mod/x1600_hiby_r1_sound_card.sh" "$root/module_driver/"
    stub rmmod 'exit 0'
}

codecload() {
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run codec_cs43131.sh; run x1600_hiby_r1_sound_card.sh)
    grep -E '^(insmod|rmmod) ' "$root/ev/calls" | cut -d' ' -f1,2 | paste -sd,
}

t_r1_codec_load() {
    local open='insmod codec_cs43131.ko,insmod x1600_hiby_r1_sound_card.ko'
    codecroot r1_codec_load
    boot
    expect "the open pair" eq "$(codecload)" "$open"
    expect "stock values" called "insmod codec_cs43131.ko cs43131_i2c_bus_num=3 cs43131_pwr_gpio=PB02 cs43131_pwr_en_level=1 cs43131_rst_gpio=PB21 cs43131_rst_en_level=1 cs43131_mute_gpio=-1 cs43131_mute_en_level=-1 cs43131_po_sel_gpio=-1 cs43131_po_sel_en_level=-1"
    expect "no codec line" eq "$(state codec)" ""
    expect "no pend" test ! -e "$root/usr/data/funeos/codecfail.pend"
    stub ubiattach 'exit 1'
    : > "$root/proc/mounts"
    boot
    expect "data failed: the open pair" eq "$(codecload)" "$open"
    stub insmod '[ "$1" != codec_cs43131.ko ]'
    expect "the open codec fails: no stock pair" eq "$(codecload)" "$open"
    (cd "$root/module_driver" && run codec_cs43131.sh)
    expect "the open codec fails: its rc" eq "$?" 1
    finish r1_codec_load
}

r1carried() {
    local name=$1 file=$2 m
    r1root "$name"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic codec remote\n' > "$root/etc/funeos-kernel"
    cp "$here/rootfs/module_driver/soc_fb.sh" "$here/rootfs/module_driver/soc_aic.sh" \
        "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh" "$root/module_driver/"
    for m in sa_earpods_adc.sh codec_cs43131.sh x1600_hiby_r1_sound_card.sh; do
        cp "$r1mod/$m" "$root/module_driver/"
    done
    mkdir -p "$root/usr/data/funeos/dev"
    echo 2 > "$root/usr/data/funeos/$file"
    boot
    expect "$file: exit 0" eq "$rc" 0
    expect "$file: removed" test ! -e "$root/usr/data/funeos/$file"
    expect "$file: no codec, remote or vendor line" eval '! grep -q "^codec \|^remote \|^vendor " "$root/tmp/funeos-kernel-state"'
    expect "$file: our modules" eq "$(loads "${r1mods[@]}")" "${r1mods[*]//.sh/.ko}"
    expect "$file: no pend written" test ! -e "$root/usr/data/funeos/codecfail.pend" -a ! -e "$root/usr/data/funeos/remotefail.pend"
    finish "$name"
}
t_r1_codecfail() { r1carried r1_codecfail codecfail; }
t_r1_codecfail_pend() { r1carried r1_codecfail_pend codecfail.pend; }
t_r1_codechang() { r1carried r1_codechang codechang; }
t_r1_nocodec() { r1carried r1_nocodec dev/nocodec; }
t_r1_remotefail() { r1carried r1_remotefail remotefail; }
t_r1_remotehang() { r1carried r1_remotehang remotehang; }
t_r1_noremote() { r1carried r1_noremote dev/noremote; }
t_r1_remotefailtest() { r1carried r1_remotefailtest dev/remotefailtest; }

remoteroot() {
    r1root "$1"
    printf 'tree abc123\nuname 4.4.94+ #1\nxImage 0f\nsets kernel base fb aic remote\n' > "$root/etc/funeos-kernel"
    cp "$r1mod/sa_earpods_adc.sh" "$root/module_driver/"
    stub rmmod 'exit 0'
}

stock_remote='sea_adc_channel=2 sea_sdev_name=headset sea_pwr_name=aldo4 sea_play_pause_min=0 sea_play_pause_max=10 sea_volume_up_min=50 sea_volume_up_max=250 sea_volume_down_min=350 sea_volume_down_max=550 sea_poll_ms=10 sea_play_pause_press_hold_ms=500 sea_play_pause_press_hold_repeat_ms=200 sea_play_pause_release_reset_ms=500'
r1_remote="$stock_remote sea_sense_channel=1 sea_sense_min=2800 sea_sense_max=3300 sea_remote_min=600 sea_remote_max=3000 sea_band_min=500 sea_band_max=2800 sea_stock_keys=0 sea_start_on=1"

t_r1_remote_open() {
    local f
    remoteroot r1_remote_open
    f=$root/usr/data/funeos
    mkdir -p "$f/dev"
    echo 2 > "$f/remotefail"
    echo 2 > "$f/remotehang"
    echo > "$f/remotefail.pend"
    : > "$f/dev/noremote"
    : > "$f/dev/remotefailtest"
    boot
    expect "remotefail removed" test ! -e "$f/remotefail"
    expect "remotehang removed" test ! -e "$f/remotehang"
    expect "the pend removed" test ! -e "$f/remotefail.pend"
    expect "noremote removed" test ! -e "$f/dev/noremote"
    expect "remotefailtest removed" test ! -e "$f/dev/remotefailtest"
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run sa_earpods_adc.sh)
    expect "exit 0" eq "$?" 0
    expect "the open module, the table's values" eq "$(grep -E '^(insmod|rmmod) ' "$root/ev/calls")" "insmod sa_earpods_adc.ko $r1_remote"
    expect "no remote line" eq "$(state remote)" ""
    expect "no pend written" test ! -e "$f/remotefail.pend"
    stub insmod 'exit 1'
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run sa_earpods_adc.sh)
    expect "a failed load: its rc" eq "$?" 1
    expect "a failed load: no stock module" eq "$(grep -E '^(insmod|rmmod) ' "$root/ev/calls" | cut -d' ' -f1,2)" "insmod sa_earpods_adc.ko"
    finish r1_remote_open
}

r1_keys='adc_init_value=3300 adc_channel=0 adc_deviation=100 adc_key_detectime=20 debug=0 key1_code=164 key1_reuse_code=165 key1_multifunc_enable=0 key1_value=0 key2_code=114 key2_reuse_code=115 key2_multifunc_enable=0 key2_value=1000 key3_code=115 key3_reuse_code=114 key3_multifunc_enable=0 key3_value=1650'
for n in 4 5 6 7 8; do
    r1_keys+=" key${n}_code=-1 key${n}_reuse_code=-1 key${n}_multifunc_enable=-1 key${n}_value=-1"
done

loader() {
    : > "$root/ev/calls"
    (cd "$root/module_driver" && run "$1")
    rc=$?
    grep -E '^(insmod|rmmod) ' "$root/ev/calls" > "$root/ev/loads"
}

t_r1_keys() {
    r1root r1_keys
    cp "$r1mod/keyboard_adc_multifunc.sh" "$root/module_driver/"
    loader keyboard_adc_multifunc.sh
    expect "exit 0" eq "$rc" 0
    expect "the open module, 20 ms" eq "$(cat "$root/ev/loads")" "insmod keyboard_adc_multifunc.ko $r1_keys"
    stub insmod 'exit 1'
    loader keyboard_adc_multifunc.sh
    expect "a failed load: its rc" eq "$rc" 1
    expect "a failed load: no stock module" eq "$(cut -d' ' -f1,2 "$root/ev/loads")" "insmod keyboard_adc_multifunc.ko"
    finish r1_keys
}

t_v1_keys() {
    local v1_keys='adc_init_value=3300 adc_channel=0 adc_deviation=100 adc_key_detectime=20 debug=0 key1_code=164 key1_value=0 key2_code=163 key2_value=2200 key3_code=115 key3_value=1750 key4_code=114 key4_value=1115 key5_code=-1 key5_value=-1 key6_code=-1 key6_value=-1 key7_code=-1 key7_value=-1 key8_code=-1 key8_value=-1'
    mkroot v1_keys
    cp "$here/rootfs/module_driver/keyboard_adc.sh" "$root/module_driver/"
    loader keyboard_adc.sh
    expect "exit 0" eq "$rc" 0
    expect "the open module, 20 ms" eq "$(cat "$root/ev/loads")" "insmod keyboard_adc.ko $v1_keys"
    stub insmod 'exit 1'
    loader keyboard_adc.sh
    expect "a failed load: its rc" eq "$rc" 1
    expect "a failed load: no stock module" eq "$(cut -d' ' -f1,2 "$root/ev/loads")" "insmod keyboard_adc.ko"
    finish v1_keys
}

stock_gauge='fuel_gauge="18,0A,65,65,69,6A,6A,68,66,61,5F,59,53,4F,4A,46,42,3B,33,29,24,33,45,4B,27,21,0C,CD,20,40,43,4A,4F,4D,4E,4E,3C,1A,65,30,09,43,11,38,70,9A,B5,1E,44,77,97,9B,80,CD,FF,CB,2F,00,64,A5,B5,08,40,99"'

gauge_case() {
    local name=$1 dir=$2 pin=$3
    if [[ $name == r1_* ]]; then r1root "$name"; else mkroot "$name"; fi
    cp "$dir/cw2015.sh" "$root/module_driver/"
    loader cw2015.sh
    expect "exit 0" eq "$rc" 0
    expect "the open module, the stock values" eq "$(cat "$root/ev/loads")" \
        "insmod cw2015.ko i2c_bus_num=0 int_gpio=$pin ${stock_gauge//\"/}"
    stub insmod 'exit 1'
    loader cw2015.sh
    expect "a failed load: its rc" eq "$rc" 1
    expect "a failed load: no stock module" eq "$(cut -d' ' -f1,2 "$root/ev/loads")" "insmod cw2015.ko"
    finish "$name"
}
t_v1_gauge() { gauge_case v1_gauge "$here/rootfs/module_driver" -1; }
t_r1_gauge() { gauge_case r1_gauge "$r1mod" PA09; }

stock_touch() {
    echo "cst_i2c_bus_num=1 cst_i2c_addr=0x15 cst_x_coords_min=0 cst_y_coords_min=0 cst_x_coords_max=$1" \
        "cst_y_coords_max=$2 cst_x_coords_flip=0 cst_y_coords_flip=0 cst_x_y_coords_exchange=0 cst_reset_gpio=PA17" \
        "cst_irq_gpio=PA16 cst_power_en_gpio=-1 cst_power_en_level=1 cst_max_touch_number=1 cst_regulator_name=aldo2"
}

touch_loads() {
    cp "$2/cst8xx_touch.sh" "$root/module_driver/"
    loader cst8xx_touch.sh
    expect "exit 0" eq "$rc" 0
    expect "the open module, the stock values" eq "$(cat "$root/ev/loads")" "insmod cst8xx_touch.ko $(stock_touch "$3" "$4")"
    stub insmod 'exit 1'
    loader cst8xx_touch.sh
    expect "a failed load: its rc" eq "$rc" 1
    expect "a failed load: no stock module" eq "$(cut -d' ' -f1,2 "$root/ev/loads")" "insmod cst8xx_touch.ko"
    finish "$1"
}

t_v1_touch() {
    mkroot v1_touch
    touch_loads v1_touch "$here/rootfs/module_driver" 240 320
}

t_r1_touch() {
    r1root r1_touch
    touch_loads r1_touch "$r1mod" 480 800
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
