#!/usr/bin/env bash
set -euo pipefail

f=${1:?usage: adbdcheck.sh ADBD ARCH}
arch=${2:?usage: adbdcheck.sh ADBD ARCH}
wants=(/dev/usb-ffs/adb/ep0 /dev/android_adb /sbin/usb_adb_enable.sh shell: exec: "adbd: waitpid %d errno %d"
    "adbd: no /dev/usb-ffs/adb/ep0 and no /dev/android_adb, waiting")
bads=("ADB server didn't ACK" "tcp:%d" "jdwp-control" "Using USB")
case $arch in
    a64) wants+=(WINUSB) os="the WINUSB descriptor" ;;
    mips) bads+=(WINUSB DeviceInterfaceGUID) os="no MS OS descriptor" ;;
    *) echo "adbdcheck: arch $arch, want a64 or mips" >&2; exit 2 ;;
esac
s=$(strings -n 5 "$f")
for want in "${wants[@]}"; do
    grep -qxF "$want" <<<"$s" || { echo "adbdcheck: $f has no $want" >&2; exit 1; }
done
for bad in "${bads[@]}"; do
    ! grep -qF "$bad" <<<"$s" || { echo "adbdcheck: $f holds '$bad'" >&2; exit 1; }
done
echo "adbdcheck: $f usb functionfs only, $os, shell and exec services, no host server, no tcp or jdwp listener"
