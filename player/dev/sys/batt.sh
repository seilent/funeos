here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
D "rm -f /data/funeos/dev/capacity /data/funeos/dev/onbatt /data/funeos/dev/lowbatt /data/funeos/dev/sd_pause; cat /sys/class/power_supply/battery/capacity /sys/class/power_supply/usb/online /sys/class/power_supply/ac/online; /usr/bin/funeos.sh restart"
sleep 36
mark
D "touch /data/funeos/dev/onbatt"
for c in 16 15 10 5 16 15; do D "echo $c > /data/funeos/dev/capacity"; sleep 11; done
since | grep -E "battery|toast"
D "rm -f /data/funeos/dev/capacity /data/funeos/dev/onbatt"
