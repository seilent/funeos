#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

guarded=(optproc_for_boot.sh optproc_for_boot_1291.sh optproc_for_updater.sh optproc_for_updater_1291.sh
    sony_tovis_updater.sh cxd3778gf_ucom_fwupdate.sh cxd3778gf_ucom_fwerase.sh nfc_cxd225x_updater.sh)
blobs=('Sony_Tovis_*.bin' cxd3778gf_ucom_fw_00_16.bin cxd225x_firmware.bin cxd225x_config.txt)
banned=('start adbd' 'start sshd' 'start icx_console' 'class_start hagoromo')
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
rcs=(init.rc)
while read -r w f; do
    [[ $w == import ]] && rcs+=("${f#/}")
done < "$rd/init.rc"
for f in "${rcs[@]}"; do
    [[ -f $rd/$f ]] || die "init.rc imports $f, which the ramdisk lacks"
    for b in "${banned[@]}"; do
        ! sed 's/^[[:space:]]*//; s/[[:space:]]*$//' "$rd/$f" | grep -qxF -- "$b" || die "$f runs $b"
    done
done
echo "verify: ${rcs[*]}: none of the ${#banned[@]} banned lines, no sbin/funeos-adb.sh"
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
