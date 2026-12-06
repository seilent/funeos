here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
adb -s $S push $here/chargedev.sh /data/funeos/dev/chargedev.sh > /dev/null
D "rm -f /data/funeos/dev/charge.out; cd /data/funeos/dev && sh -c 'nohup setsid sh chargedev.sh > charge.out 2>&1 < /dev/null &'; sleep 1"
t0=$(date +%s)
last=x
for i in $(seq 1 75); do
  now=$(adb devices | grep -c "^$S.*device$")
  [ "$now" != "$last" ] && echo "$(( $(date +%s) - t0 )) s adb $now"
  last=$now; sleep 1
done
D "cat /data/funeos/dev/charge.out" | awk 'NR==1 || /done|functions/ || prev != $3 {print} {prev=$3}'
D "rm -f /data/funeos/dev/chargedev.sh /data/funeos/dev/charge.out"
