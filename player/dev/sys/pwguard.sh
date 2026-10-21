L=/tmp/funeos/funeos.log
V=/data/funeos/dev
O=/data/funeos/dev/pwguard.out
n0=$(wc -l < $L)
echo "start $(cat /proc/uptime)"
echo poweroff > $V/sd_pause
[ "$(cat $V/sd_pause)" = poweroff ] || { echo "sd_pause not set"; exit 1; }
p=$(pidof funeos)
touch $V/onbatt
echo 0 > $V/capacity
i=0
while [ $i -lt 400 ]; do
  tail -n +$((n0 + 1)) $L | grep -q "funeos: power off" && break
  usleep 100000; i=$((i + 1))
done
echo "power off line after $i ticks $(cat /proc/uptime)"
i=0
while [ $i -lt 200 ]; do
  tail -n +$((n0 + 1)) $L | grep -q "sd_pause at poweroff" && break
  usleep 100000; i=$((i + 1))
done
echo "pause line after $i ticks"
ls -l /tmp/funeos/funeos.poweroff /tmp/funeos/funeos.stop 2>&1
rm -f /tmp/funeos/funeos.poweroff
[ -e /tmp/funeos/funeos.poweroff ] && echo "MARKER STILL PRESENT"
kill -9 $p
rm -f $V/capacity $V/onbatt $V/sd_pause
echo "killed $p $(cat /proc/uptime)"
ls -l /tmp/funeos/funeos.poweroff 2>&1
tail -n +$((n0 + 1)) $L | grep -E "battery|power|sd_pause|sd "
echo done
