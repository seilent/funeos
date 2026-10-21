#!/bin/sh

P=/data/funeos/bt-probe
SD=/mnt/sd_0/funeos/bt
o=/mnt/sd_0/funeos/btart-probe
FB=$P/funeos-bt
export FUNEOS_BT_BIN=$P/bin FUNEOS_BT_ETC=$P/etc
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/var/run/dbus/system_bus_socket

mode=$1
addr=$2
if [ -z "$addr" ]; then
    echo "usage: art.sh art|first|sdp|drop ADDR [ARGS]"
    exit 2
fi
mkdir -p $o
read u x < /proc/uptime
log=$o/$mode-${u%.*}.txt

up() {
    local u x
    read u x < /proc/uptime
    echo "$u"
}

ctl() {
    "$SD/bluetoothctl" "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | tr -d '\r' | grep -v '^\[.*\]# *$'
}

if ! mkdir /tmp/funeos-devlock 2> /dev/null; then
    echo "device lock held by $(cat /tmp/funeos-devlock/owner 2> /dev/null)" > $log
    echo "ART END" >> $log
    exit 75
fi
echo "btart art.sh $$" > /tmp/funeos-devlock/owner

finish() {
    echo "== $(up) stack stop" >> $log
    sh $FB stop < /dev/null >> $log 2>&1
    echo "rfkill $(cat /sys/class/rfkill/rfkill0/state)" >> $log
    funeos.sh restart < /dev/null >> $log 2>&1
    rm -rf /tmp/funeos-devlock
    echo "ART END" >> $log
}
trap finish EXIT

{
    echo "== $(up) funeos stop"
    funeos.sh stop < /dev/null
    sh $FB stop < /dev/null
    echo "== $(up) init"
    sh $FB init < /dev/null
    echo "init rc $?"
    sh $FB role sink < /dev/null
    echo "role rc $?"
    ctl power on | tail -n 1
    echo "== $(up) connect $addr"
    ctl --timeout 20 connect "$addr" | tail -n 3
    i=0
    while [ $i -lt 40 ] && ! ctl info "$addr" | grep -q "Connected: yes"; do
        i=$((i + 1))
        sleep 0.5
    done
    ctl info "$addr" | grep -E "Connected|Paired|Name"
    sleep 3
    echo "== $(up) bipcheck $*"
    $P/funeos-bipcheck "$@" < /dev/null
    echo "bipcheck rc $?"
    tail -n 20 /tmp/funeos/funeos-bt/bluetoothd.log 2> /dev/null
} >> $log 2>&1
