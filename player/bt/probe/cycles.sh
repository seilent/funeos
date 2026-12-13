#!/bin/sh

o=${O:-/mnt/sd_0/funeos/bt-probe}
b=/mnt/sd_0/funeos/bt
fb=${FB:-/usr/libexec/funeos-bt/funeos-bt}
run=/tmp/funeos/funeos-bt
log=$o/probe.log
n=${N:-50}
mkdir -p $o

cs() { local u x; read u x < /proc/uptime; echo "${u%.*}${u#*.}"; }
say() { echo "$(cs) $*" >> $log; }
ds() { $b/dbus-send --system --print-reply --dest=org.bluez /org/bluez/hci0 "$@" 2> /dev/null; }
uuid() { ds org.freedesktop.DBus.Properties.Get string:org.bluez.Adapter1 string:UUIDs | grep -q 0000110b; }
power() { ds org.freedesktop.DBus.Properties.Set string:org.bluez.Adapter1 string:Powered variant:boolean:true > /dev/null; }
left() { local p; for p in dbus-daemon hciattach bluetoothd bluealsad; do pidof $p > /dev/null && echo -n "$p "; done; }
hwerr() { grep -c "HCI Event: Hardware Error" $o/btmon.txt 2> /dev/null; }
tmo() { cat $run/bccmd.log $run/psload.log 2> /dev/null | grep -c -e "Initialization timed out" -e "no BCSP link"; }
anon() { awk '/^AnonPages/ {print $2}' /proc/meminfo; }
pss() {
    local s=0 p v
    for p in $(pidof dbus-daemon hciattach bluetoothd bluealsad); do
        v=$(awk '/^Pss:/ {s += $2} END {print s}' /proc/$p/smaps)
        s=$((s + v))
    done
    echo $s
}

bringup() {
    local t0 t1 t2 t3 rc1 rc2 i
    t0=$(cs)
    sh $fb init < /dev/null > /dev/null 2>&1
    rc1=$?
    t1=$(cs)
    sh $fb role sink -c aptx -c aptx-hd --io-rt-priority=9 --initial-volume=50 < /dev/null > /dev/null 2>&1
    rc2=$?
    t2=$(cs)
    i=0
    while [ $i -lt 100 ]; do
        power
        uuid && break
        i=$((i + 1))
        sleep 0.05
    done
    t3=$(cs)
    up=0
    uuid && up=1
    echo "init $((t1 - t0)) rc $rc1 role $((t2 - t1)) rc $rc2 total $((t3 - t0)) up $up"
}

stopit() {
    local t0 t1 rc
    t0=$(cs)
    sh $fb stop < /dev/null > /dev/null 2>&1
    rc=$?
    t1=$(cs)
    echo "stop $((t1 - t0)) rc $rc rfkill $(cat /sys/class/rfkill/rfkill0/state) left [$(left)]"
    return $rc
}

kinit() {
    local m0 at bc t0 t1 l0 r rc
    m0=$(tmo)
    at=$(tail -1 /tmp/funeos/funeos-bt.log | cut -d' ' -f3-)
    bc=0
    pidof bccmd funeos-psload > /dev/null && bc=1
    t0=$(cs)
    FUNEOS_BT_WAIT=0 sh $fb stop < /dev/null > /dev/null 2>&1
    rc=$?
    t1=$(cs)
    l0=$(left)
    if [ $rc != 0 ]; then
        say "killed init $1 psload $bc last [$at] stop $((t1 - t0)) rc $rc left [$l0], no bringup after it"
        return $rc
    fi
    sleep 0.5
    r=$(bringup)
    say "killed init $1 psload $bc last [$at] stop $((t1 - t0)) rc 0 left [$l0] then $r psload_timeout $(($(tmo) - m0))"
    sh $fb stop < /dev/null > /dev/null 2>&1
    rc=$?
    sleep 0.5
    [ $rc = 0 ] || say "killed init $1: the stop after its bringup exited $rc"
    return $rc
}

sfail() {
    say "BT STOP FAIL $1: funeos-bt stop exited $2, so no init after it and the cycles end here"
    kill $mon
    sleep 0.5
    say "hwerr total $(hwerr)"
    exit 3
}

: > $log
say "start"
$b/btmon -t > $o/btmon.txt 2>&1 &
mon=$!
sleep 1

say "mem up anon $(anon) pss $(pss)"
s=$(stopit)
sr=$?
say "$s"
[ $sr = 0 ] || sfail "the first stop" $sr
sleep 1
say "mem down anon $(anon) pss $(pss)"

i=1
while [ $i -le $n ]; do
    h0=$(hwerr); m0=$(tmo)
    r=$(bringup)
    sleep 0.3
    s=$(stopit)
    sr=$?
    say "cycle $i $r $s hwerr $(($(hwerr) - h0)) psload_timeout $(($(tmo) - m0))"
    [ $sr = 0 ] || sfail "cycle $i" $sr
    i=$((i + 1))
done

for w in 20 1; do
    ( setsid sh $fb init < /dev/null > /dev/null 2>&1 & )
    sleep 0.3
    t0=$(cs)
    FUNEOS_BT_WAIT=$w sh $fb stop < /dev/null > /dev/null 2>&1
    sr=$?
    t1=$(cs)
    l0=$(left)
    sleep 2
    say "stop during init wait $w: stop $((t1 - t0)) rc $sr rfkill $(cat /sys/class/rfkill/rfkill0/state) left [$l0] after 2 s [$(left)] ok $([ -e /tmp/funeos/funeos-bt.ok ] && echo 1 || echo 0) lock $([ -d /tmp/funeos/funeos-bt.lock ] && echo 1 || echo 0)"
    for p in $(pidof hciattach); do kill -9 $p; done
    [ $sr = 0 ] || sfail "the stop during init wait $w" $sr
done

for d in 0.3 0.5 0.7 0.9; do
    ( setsid sh $fb init < /dev/null > /dev/null 2>&1 & )
    sleep $d
    kinit "at $d" || sfail "the killed init at $d" $?
done

for d in 0 0.1 0.2 0.3 0.4 0.5; do
    ( setsid sh $fb init < /dev/null > /dev/null 2>&1 & )
    k=0
    while ! pidof bccmd funeos-psload > /dev/null && [ $k -lt 300 ]; do k=$((k + 1)); sleep 0.01; done
    sleep $d
    kinit "psload plus $d" || sfail "the killed init psload plus $d" $?
done

( setsid sh $fb init < /dev/null > /dev/null 2>&1 & )
sleep 0.5
t0=$(cs)
sh $fb stop < /dev/null > /dev/null 2>&1
sr=$?
t1=$(cs)
sleep 0.3
say "boot case: stop 0.5 s after init: stop $((t1 - t0)) rc $sr rfkill $(cat /sys/class/rfkill/rfkill0/state) left [$(left)]"
[ $sr = 0 ] || sfail "the boot case stop" $sr

kill $mon
sleep 0.5
say "hwerr total $(hwerr)"
say "done"
