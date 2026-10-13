#!/bin/sh

P=/data/funeos/bt-probe
SD=/mnt/sd_0/funeos/bt
L=$P/log
FB=$P/funeos-bt
run=/tmp/funeos-bt
export FUNEOS_BT_BIN=$P/bin FUNEOS_BT_ETC=$P/etc
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/var/run/dbus/system_bus_socket

up() {
    local u x
    read u x < /proc/uptime
    echo "$u"
}

say() {
    echo "== $(up) $*"
}

c() {
    echo "\$ $*"
    "$@" 2>&1
    echo "rc $?"
}

ctl() {
    echo "\$ bluetoothctl $*"
    "$SD/bluetoothctl" "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | tr -d '\r' | grep -v '^\[.*\]# *$'
}

lock() {
    if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
        echo "device lock held by $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
        echo "PROBE END"
        exit 75
    fi
    echo "m9a bt probe $$" > /tmp/funeos-devlock/owner
    trap 'rm -rf /tmp/funeos-devlock; echo "PROBE END"' EXIT
}

bt_ps() {
    ps | grep -E 'dbus-daemon|hciattach|bluetoothd|bluealsad|bt-agent|bt-monitor|bt-media|btmon|fdprobe' | grep -v grep
}

pids() {
    local n p x
    for n in bus hciattach bluetoothd bluealsad; do
        [ -r $run/$n.pid ] || { echo "$n: no pid file"; continue; }
        read -r p x < $run/$n.pid
        echo "$n: pid $p file [$x] cmdline [$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null)]"
    done
}

uuids() {
    "$SD/bluetoothctl" show 2>&1 | grep -E 'UUID|Powered|Discoverable|Pairable'
}

stock_off() {
    say "stock stack off"
    c /usr/bin/bt_done
    killall bt-agent bt-monitor bt-media 2>/dev/null
    sleep 1
    bt_ps
    echo "rfkill $(cat /sys/class/rfkill/rfkill0/state)"
}

stock_on() {
    say "stock bt_init"
    c /usr/bin/bt_init
    sleep 2
    bt_ps
    ls -l /tmp/bt_init_ok
    echo "rfkill $(cat /sys/class/rfkill/rfkill0/state)"
}

mem() {
    local p n a s tot=0 pss=0
    grep -E 'MemFree|^Cached' /proc/meminfo
    for p in $(pidof dbus-daemon hciattach bluetoothd bluealsad bt-agent bt-monitor bt-media); do
        n=$(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-60)
        a=$(awk '/^Anonymous:/ {s += $2} END {print s + 0}' /proc/$p/smaps)
        s=$(awk '/^Pss:/ {s += $2} END {print s + 0}' /proc/$p/smaps)
        echo "pid $p pss $s anon $a [$n]"
        tot=$((tot + a))
        pss=$((pss + s))
    done
    echo "bt total pss $pss anon $tot"
    echo "system anon $(cat /proc/[0-9]*/smaps 2>/dev/null | awk '/^Anonymous:/ {s += $2} END {print s + 0}')"
}

cpu() {
    local p a b n
    for p in $(pidof dbus-daemon hciattach bluetoothd bluealsad); do
        echo "$p $(awk '{print $14 + $15}' /proc/$p/stat)" >> $L/cpu.0
    done
    sleep "$1"
    for p in $(pidof dbus-daemon hciattach bluetoothd bluealsad); do
        a=$(awk -v p=$p '$1 == p {print $2}' $L/cpu.0)
        b=$(awk '{print $14 + $15}' /proc/$p/stat)
        n=$(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-40)
        echo "pid $p ticks $((b - ${a:-0})) in $1 s [$n]"
    done
    rm -f $L/cpu.0
}

p_off() {
    stock_off
    rm -f /tmp/bt_init_ok
}

p_stock4() {
    p_load "bluez 4 (stock, as booted)"
}

p_aac() {
    say "aac bench"
    c "$SD/bt-aacbench-Release" 30
    c "$SD/bt-aacbench-MinSizeRel" 30
}

p_init() {
    say "btmon and init"
    sh $FB stop
    rm -f $L/btmon.snoop
    "$SD/btmon" -w $L/btmon.snoop > /dev/null 2>&1 &
    echo $! > $L/btmon.pid
    sleep 1
    c sh $FB init
    sleep 2
    cat /tmp/funeos-bt.log | tail -n 12
    pids
    bt_ps
    ctl show
    ctl power on
    sleep 1
    ctl show
    kill "$(cat $L/btmon.pid)"
    sleep 1
    "$SD/btmon" -r $L/btmon.snoop > $L/btmon.txt 2>&1
    echo "btmon lines $(wc -l < $L/btmon.txt)"
    echo "mgmt lines:"
    grep -E 'Read Management Version|Read Management Supported|Read Controller Information|Unknown Command|Not Supported|Version: 1\.' $L/btmon.txt | sort | uniq -c | head -40
    grep -A12 'Read Controller Information' $L/btmon.txt | head -40
    grep -c SetDiscoveryFilter $L/btmon.txt
}

p_scan() {
    say "scan 15 s, not discoverable"
    ctl --timeout 15 scan on | grep -E 'NEW|Discovery' | head -20
    ctl show | grep -E 'Discoverable|Pairable|Discovering'
}

p_roles() {
    local i
    say "role sink"
    c sh $FB role sink -c aptx -c aptx-hd --io-rt-priority=9 --initial-volume=50
    for i in 1 2 3 4 5 6 7 8 9 10; do
        uuids | grep -q 0000110b && break
        sleep 0.5
    done
    uuids
    c sh $FB role --query
    say "role source"
    c sh $FB role source -c aptx -c aptx-hd -c ldac --a2dp-force-audio-cd --ldac-abr --io-rt-priority=9
    for i in 1 2 3 4 5 6 7 8 9 10; do
        uuids | grep -q 0000110a && break
        sleep 0.5
    done
    uuids
    c sh $FB role --query
}

p_footprint() {
    say "footprint bluez 5 idle, adapter powered, role $(cat $run/bluealsad.role 2>/dev/null)"
    mem
    cpu 60
}

p_load() {
    say "memory, $1, funeos running"
    mem
}

p_restart() {
    local i v
    for i in 1 2 3; do
        say "restart $i"
        c sh $FB stop
        echo "rfkill after stop $(cat /sys/class/rfkill/rfkill0/state), socket $(ls /var/run/dbus/system_bus_socket 2>&1)"
        bt_ps
        c sh $FB init
        sleep 1
        ctl power on | tail -n 2
        ctl show | grep Powered
    done
    for v in 0.2 0.1 0.05 0; do
        say "rfkill off time $v"
        c sh $FB stop
        FUNEOS_BT_OFF=$v sh $FB init
        echo "init rc $?"
        sleep 1
        ctl power on | tail -n 2
        ctl show | grep Powered
    done
    say "timings"
    grep -E 'start bus|bus socket|start hciattach|hci0 up|start bluetoothd|init done|failed' /tmp/funeos-bt.log | tail -n 40
}

p_reused() {
    say "pid file naming an unrelated live pid"
    local a=$(pidof adbd)
    c sh $FB init
    mv $run/hciattach.pid $L/hciattach.pid.real
    echo "$a /usr/bin/hciattach -n -s 115200 ttyS0 any 3000000" > $run/hciattach.pid
    c sh $FB stop
    echo "adbd $a alive: $(kill -0 $a && echo yes || echo no)"
    bt_ps
    killall hciattach 2>/dev/null
    rm -f $L/hciattach.pid.real
}

p_warm() {
    say "warm reset: daemons stopped, rfkill left at 1, bccmd psload"
    c sh $FB init
    for n in bluetoothd hciattach; do
        kill "$(cut -d' ' -f1 $run/$n.pid)"
    done
    sleep 2
    echo "rfkill $(cat /sys/class/rfkill/rfkill0/state)"
    c /usr/bin/bccmd -t bcsp -d /dev/ttyS0 -b 115200 psload -r $run/csr8811.psr
    c sh $FB stop
}

p_buskill() {
    say "bus kill"
    c sh $FB init
    c sh $FB role sink
    sleep 2
    "$SD/bt-fdprobe" watch 20 > $L/watch.txt 2>&1 &
    local w=$!
    sleep 2
    bt_ps
    kill -9 "$(cut -d' ' -f1 $run/bus.pid)"
    sleep 3
    bt_ps
    echo "fdprobe alive: $(kill -0 $w 2>/dev/null && echo yes || echo no)"
    cat $L/watch.txt
    ls -l /var/run/dbus/ /var/run/messagebus.pid 2>&1
    c sh $FB stop
    c sh $FB init
    sleep 1
    ctl power on | tail -n 2
    ctl show | grep Powered
    sleep 15
    cat $L/watch.txt
}

p_fd() {
    say "fd passing on stock 1.8.8"
    c sh $FB init
    "$SD/bt-fdprobe" serve > $L/serve.txt 2>&1 &
    local s=$!
    sleep 1
    c "$SD/bt-fdprobe" call
    kill $s
    cat $L/serve.txt
    c sh $FB stop
    say "fd passing on static 1.16.2"
    mkdir -p /var/run/dbus
    rm -f /var/run/dbus/system_bus_socket
    "$SD/dbus-daemon" --config-file=$P/etc/system.conf --nofork --nopidfile > $L/dbus116.txt 2>&1 &
    local d=$!
    sleep 1
    "$SD/bt-fdprobe" serve > $L/serve.txt 2>&1 &
    s=$!
    sleep 1
    c "$SD/bt-fdprobe" call
    kill $s $d
    cat $L/serve.txt $L/dbus116.txt
    rm -f /var/run/dbus/system_bus_socket
}

p_machineid() {
    say "machine-id absent"
    local m=/var/lib/dbus/machine-id
    cp $m $L/machine-id.stock
    rm -f $m
    mkdir -p /var/run/dbus
    rm -f /var/run/dbus/system_bus_socket
    /usr/bin/dbus-daemon --config-file=$P/etc/system.conf --nofork --nopidfile > $L/mid.txt 2>&1 &
    local d=$!
    sleep 2
    echo "bus alive: $(kill -0 $d 2>/dev/null && echo yes || echo no), socket $(ls /var/run/dbus/system_bus_socket 2>&1)"
    "$SD/dbus-send" --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.ListNames 2>&1 | head -4
    kill $d
    cat $L/mid.txt
    say "machine-id shipped"
    cp $P/machine-id $m
    c sh $FB init
    sleep 1
    ctl show | head -3
    c sh $FB stop
    cat $m
}

p_reregister() {
    local i
    say "endpoint re-registration after a bluetoothd restart"
    c sh $FB init
    ctl power on | tail -n 1
    c sh $FB role sink
    sleep 2
    uuids | grep 0000110b
    kill -9 "$(cut -d' ' -f1 $run/bluetoothd.pid)"
    sleep 1
    "$P/bin/bluetoothd" -n -E -f $run/main.conf -P hostname,battery,deviceinfo,scanparam,gap,rap > $L/btd2.txt 2>&1 &
    local b=$!
    for i in 1 2 3 4 5 6 7 8 9 10; do
        sleep 1
        uuids | grep -q 0000110b && break
    done
    echo "after $i s:"
    uuids
    bt_ps
    kill $b
    sleep 1
    c sh $FB stop
}

p_timing() {
    say "endpoint timing"
    c sh $FB init
    ctl power on | tail -n 1
    "$SD/dbus-monitor" --system "type='signal'" > $L/mon.txt 2>&1 &
    local m=$!
    sleep 1
    echo "t0 $(up)"
    c sh $FB role sink -c aptx -c aptx-hd
    sleep 3
    echo "t1 $(up)"
    c sh $FB role none
    sleep 3
    echo "t2 $(up)"
    c sh $FB role source -c aptx -c aptx-hd -c ldac --a2dp-force-audio-cd --ldac-abr
    sleep 3
    kill $m
    grep -E 'time=|NameOwnerChanged|UUIDs|string "0000110[ab]' $L/mon.txt | grep -E 'NameOwnerChanged|PropertiesChanged|0000110|bluealsa' | head -60
    c sh $FB stop
}

p_handoff() {
    say "handoff from a running BlueZ 5 stack"
    c sh $FB init
    c sh $FB role sink
    c sh $FB handoff
    tail -n 8 /tmp/funeos-bt.log
    bt_ps
    ls -l /tmp/bt_init_ok /tmp/funeos-bt.stockboot /tmp/funeos-bt.ok 2>&1
    c sh $FB init
    c sh $FB handoff
    tail -n 3 /tmp/funeos-bt.log
    stock_off
    rm -f /tmp/bt_init_ok /tmp/funeos-bt.stockboot
}

p_btcheck() {
    say "bt thread on the live stack: 4 role switches, then kill -9 of bluealsad"
    sh $FB stop
    $P/funeos-btcheck $FB 45 4 > $L/btcheck.txt 2>&1 &
    local b=$!
    sleep 30
    pids
    kill -9 "$(cut -d' ' -f1 $run/bluealsad.pid)"
    echo "killed bluealsad at $(up)"
    wait $b
    cat $L/btcheck.txt
    bt_ps
    grep -E 'start|term|kill|init done|failed' /tmp/funeos-bt.log | tail -n 30
    c sh $FB stop
}

p_restore() {
    say "stock restore without a reboot"
    c sh $FB stop
    sleep 0.5
    stock_on
    "$SD/dbus-send" --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.ListNames 2>&1 | grep string
    ps | grep bluetoothd | grep -v grep
    /usr/sbin/hciconfig -a 2>&1 | head -8
    stock_off
    rm -f /tmp/bt_init_ok
}

[ -e /data/funeos/dev/noaudio ] || { echo "no /data/funeos/dev/noaudio, refusing"; echo "PROBE END"; exit 1; }
lock
mkdir -p $L
say "probe $* on $(cat /proc/version | cut -c1-40)"
for p in "$@"; do
    "p_$p"
done
echo "rfkill at end $(cat /sys/class/rfkill/rfkill0/state)"
bt_ps
