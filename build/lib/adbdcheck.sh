#!/usr/bin/env bash
set -euo pipefail

f=${1:?usage: adbdcheck.sh ADBD}
s=$(strings -n 5 "$f")
for want in /dev/usb-ffs/adb/ep0 /dev/android_adb /sbin/usb_adb_enable.sh shell: exec: WINUSB; do
    grep -qxF "$want" <<<"$s" || { echo "adbdcheck: $f has no $want" >&2; exit 1; }
done
for bad in "ADB server didn't ACK" "tcp:%d" "jdwp-control" "Using USB"; do
    ! grep -qF "$bad" <<<"$s" || { echo "adbdcheck: $f holds '$bad'" >&2; exit 1; }
done
echo "adbdcheck: $f usb functionfs only, the WINUSB descriptor, shell and exec services, no host server, no tcp or jdwp listener"
