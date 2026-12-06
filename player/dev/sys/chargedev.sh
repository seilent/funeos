G=/sys/class/android_usb/android0
V=/data/funeos/dev
s() { echo "$(cut -d' ' -f1 /proc/uptime) $1 f=$(cat $G/functions) st=$(cat $G/state) lun=[$(cat $G/f_mass_storage/lun/file)]"; }
s before
touch $V/charge
i=0; while [ $i -lt 25 ]; do sleep 1; s charge; i=$((i + 1)); done
rm -f $V/charge
i=0; while [ $i -lt 25 ]; do sleep 1; s storage; i=$((i + 1)); done
grep -E "usb functions" /tmp/funeos/funeos.log | tail -3
echo done
