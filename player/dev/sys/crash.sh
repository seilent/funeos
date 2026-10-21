here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
set -u; T=$here/../../out/tmp; mkdir -p $T
step=$1
date -Is; echo "== crash window $step"
D "rm -f /data/funeos/dev/sd_pause; /usr/bin/funeos.sh restart"; sleep 7
if [ $step = clear ] || [ $step = mkdir ]; then menu_usb; fi
st
D "echo $step > /data/funeos/dev/sd_pause"
mark
case $step in
  rmdir|lun) menu_usb ;;
  clear) wake; inj key 116; sleep 1.2; inj key 106; sleep 0.6; inj key 116 ;;
  mkdir) gad && sudo -n eject $G && echo host eject ;;
esac
for i in $(seq 1 20); do since | grep -q "sd_pause at $step" && break; sleep 1; done
since | grep -E "sd |sd_pause|toast"
p=$(D "pidof funeos"); s0=$(D "cat /tmp/funeos/funeos.hb"); sleep 6; s1=$(D "cat /tmp/funeos/funeos.hb"); echo "in pause: pid $p hb $s0 -> $s1"
st
D "kill -9 $p; rm -f /data/funeos/dev/sd_pause"; echo "kill -9 $p"
if [ $step = lun ]; then gad && sudo -n eject $G && echo "host eject in the restart gap"; fi
for i in $(seq 1 20); do sleep 1; n=$(D "pidof funeos"); [ -n "$n" ] && [ "$n" != "$p" ] && break; done
sleep 6; echo "restarted $n"; since | grep -E "no heartbeat|start |sd |exit" | tail -12; st
