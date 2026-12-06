#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

guarded=(optproc_for_boot.sh optproc_for_boot_1291.sh optproc_for_updater.sh optproc_for_updater_1291.sh
    sony_tovis_updater.sh cxd3778gf_ucom_fwupdate.sh cxd3778gf_ucom_fwerase.sh nfc_cxd225x_updater.sh)
blobs=('Sony_Tovis_*.bin' cxd3778gf_ucom_fw_00_16.bin cxd225x_firmware.bin cxd225x_config.txt)
roots=(adbd sshd icx_console console)
banned=('class_start hagoromo')
for x in "${roots[@]}"; do
    banned+=("start $x" "restart $x" "setprop ctl.start $x")
done
die() {
    echo "verify: $*" >&2
    exit 1
}
board=${BOARD:-}
(($# == 3)) && [[ $3 == release || $3 == testkey || $3 == fwtest ]] &&
    [[ $board == a30 || $board == a40 || $board == a50 ]] ||
    { echo "usage: BOARD=a30|a40|a50 verify.sh <ramdisk dir> <system dir> <release|testkey|fwtest>" >&2; exit 2; }
rd=$1 sys=$2 class=$3
[[ -f $rd/init.rc && -f $sys/build.prop ]] || die "$rd has no init.rc or $sys no build.prop"
for g in "${guarded[@]}"; do
    h=$(grep -rlF -- "$g" "$rd" || true)
    [[ -z $h ]] || die "the ramdisk names $g in: $(echo "$h" | paste -sd' ')"
    h=$(find "$rd" "$sys" -name "$g" | head -n 1)
    [[ -z $h ]] || die "$h is in the image"
done
for g in "${blobs[@]}"; do
    h=$(find "$sys" -name "$g" | head -n 1)
    [[ -z $h ]] || die "$h is in the image"
done
echo "verify: no ${#guarded[@]} guarded script name in the ramdisk's files or either tree's names," \
    "no ${#blobs[@]} firmware"
[[ ! -e $rd/sbin/funeos-adb.sh ]] || die "the ramdisk holds sbin/funeos-adb.sh"
norm() {
    sed 's/#.*//; s/[[:space:]][[:space:]]*/ /g; s/^ //; s/ $//' "$1"
}
rcs=()
queue=(init.rc)
while ((${#queue[@]})); do
    f=${queue[0]}
    queue=("${queue[@]:1}")
    [[ " ${rcs[*]} " != *" $f "* ]] || continue
    [[ -f $rd/$f ]] || die "an rc file imports $f, which the ramdisk lacks"
    rcs+=("$f")
    while read -r x y _; do
        [[ $x == import ]] && queue+=("${y#/}")
    done < <(norm "$rd/$f")
done
for f in "${rcs[@]}"; do
    for x in "${banned[@]}"; do
        ! norm "$rd/$f" | grep -qxF -- "$x" || die "$f runs $x"
    done
    h=$(norm "$rd/$f" | awk '$1 == "service" || $1 == "on" || $1 == "import" {
            if (s != "" && !d) print s
            b = $3
            sub(/.*\//, "", b)
            k = $2 ~ /^(adbd|sshd|icx_console|console)$/ || b ~ /^(adbd|sshd|icx_console)$/
            s = $1 == "service" && k ? $2 : ""
            d = 0
            next
        }
        s != "" && $1 == "disabled" { d = 1 }
        END { if (s != "" && !d) print s }')
    [[ -z $h ]] || die "$f defines the service $h without disabled"
    ! norm "$rd/$f" | grep -qE '^setprop sys\.usb\.msc[0-9]* /emmc@' ||
        die "$f points a USB storage property at an internal partition"
done
echo "verify: ${rcs[*]}: none of the ${#banned[@]} banned lines, ${roots[*]} and any adbd or sshd binary disabled" \
    "where defined, no USB storage property on an internal partition, no sbin/funeos-adb.sh"
n=0
for f in "${rcs[@]}"; do
    h=$(norm "$rd/$f" | awk '
        $1 == "service" || $1 == "on" || $1 == "import" { s = $1 == "service" && $2 == "funeos"; if (s) print "service" }
        $1 == "setrlimit" && ($2 == 8 || $2 == 14) { print "bad " $0; next }
        s && ($1 == "cgroup" || $1 == "capabilities" || $1 == "seclabel" || $1 == "writepid" ||
            ($1 == "user" && $2 != "root")) { print "bad " $0 }')
    n=$((n + $(grep -c '^service$' <<< "$h" || true)))
    h=$(sed -n 's/^bad //p' <<< "$h" | paste -sd'|')
    [[ -z $h ]] || die "$f limits funeos's start: $h"
done
((n == 1)) || die "the rc files define the funeos service $n times, want 1"
h=$(find "$rd" "$sys" -name sepolicy | head -n 1)
[[ -z $h ]] || die "$h is in the image"
echo "verify: the funeos service once, as root, with no cgroup, capabilities, seclabel or writepid line, no" \
    "setrlimit 8 or 14 in any rc file, no sepolicy"
h=$(find "$sys" "$rd" -type f -perm /6000 | head -n 1)
[[ -z $h ]] || die "$h is setuid or setgid"
echo "verify: no setuid or setgid file"
[[ -f $sys/etc/passwd ]] || die "no $sys/etc/passwd"
h=$(awk -F: '$2 != "" && $2 !~ /^[*!]/ {print $1}' "$sys/etc/passwd")
[[ -z $h ]] || die "etc/passwd has unlocked entries: $(echo "$h" | paste -sd' ')"
h=$(awk -F: '$2 == "" {print $1}' "$sys/etc/passwd")
[[ -z $h ]] || die "etc/passwd has entries with no password field: $(echo "$h" | paste -sd' ')"
echo "verify: etc/passwd $(grep -c . "$sys/etc/passwd") entries, each locked"
[[ $(cat "$sys/etc/funeos/board" 2> /dev/null) == "$board" ]] || die "etc/funeos/board is not $board"
[[ $(cat "$sys/etc/funeos/trust" 2> /dev/null) == "$class" ]] || die "etc/funeos/trust is not $class"
t=1
[[ $class != release ]] || t=0
[[ $(cat "$sys/etc/funeos/testkey" 2> /dev/null) == "$t" ]] || die "etc/funeos/testkey is not $t for a $class build"
echo "verify: board $board, trust $class, testkey $t"
