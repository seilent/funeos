here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
adb -s $S push $here/pwguard.sh /data/funeos/dev/pwguard.sh > /dev/null
D "cd /data/funeos/dev && sh -c 'nohup setsid sh pwguard.sh > pwguard.out 2>&1 < /dev/null &'; sleep 1; cat pwguard.out"
for i in $(seq 1 60); do sleep 2; [ "$(D "grep -c '^done' /data/funeos/dev/pwguard.out")" = 1 ] && break; done
D "cat /data/funeos/dev/pwguard.out; rm -f /data/funeos/dev/pwguard.sh /data/funeos/dev/pwguard.out"
sleep 8; st; D "tail -n 4 /tmp/funeos/funeos.log; ls /data/funeos/dev"
