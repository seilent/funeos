here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
adb -s $S push $here/dockdev.sh /data/funeos/dev/dockdev.sh > /dev/null
D "rm -f /data/funeos/dev/dock.out; cd /data/funeos/dev && sh -c 'nohup setsid sh dockdev.sh > dock.out 2>&1 < /dev/null &'; sleep 1"
t0=$(date +%s)
last=x
for i in $(seq 1 75); do
  now=$(adb devices | grep -c "^$S.*device$")
  [ "$now" != "$last" ] && echo "$(( $(date +%s) - t0 )) s adb $now"
  last=$now; sleep 1
done
D "cat /data/funeos/dev/dock.out" | awk 'NR==1 || /done|functions/ || prev != $3 {print} {prev=$3}'
D "rm -f /data/funeos/dev/dockdev.sh /data/funeos/dev/dock.out"
