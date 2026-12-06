here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
menu_usb; st
adb -s $S push $here/chargeexp.sh /data/funeos/dev/chargeexp.sh > /dev/null
D "cd /data/funeos/dev && sh -c 'nohup setsid sh chargeexp.sh > chargeexp.out 2>&1 < /dev/null &'; sleep 1"
sleep 8; gad && sudo -n eject $G && echo "$(date +%T) host eject"
t0=$(date +%s); last=x
for i in $(seq 1 55); do
  now=$(adb devices | grep -c "^$S.*device$")
  [ "$now" != "$last" ] && echo "$(( $(date +%s) - t0 )) s after eject: adb $now"
  last=$now; sleep 1
done
D "cat /data/funeos/dev/chargeexp.out" | awk '{k=$3" "$4" "$5" "$6} k != p {print} {p=k}'
D "rm -f /data/funeos/dev/chargeexp.sh /data/funeos/dev/chargeexp.out"
