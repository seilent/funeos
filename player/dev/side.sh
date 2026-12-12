#!/bin/sh
cd "$(dirname "$0")" || exit 1
tr -d '\000' 2> /dev/null < ./funeos | grep -q -F 'funeos: auto step' ||
    { echo "./funeos runs no FUNEOS_AUTO steps (a FUNEOS_DEVCTL=0 build), not run"; exit 2; }
if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
    exit 75
fi
trap 'restart_player; rm -rf /tmp/funeos-devlock' EXIT
trap 'exit 1' HUP INT TERM
echo player-render > /tmp/funeos-devlock/owner
. ../player.sh
stop_player || exit 1
secs=${SECS:-45}
for mode in ${MODES:-warp+kick warp}; do
    echo "== $mode"
    FD_PRESENT=$mode FUNEOS_FONTS=./fonts FUNEOS_NO_SCAN=1 FUNEOS_AUTO=${CYCLES:-3} FUNEOS_SECS=$secs ./funeos &
    pid=$!
    ( sleep $((secs + 5)); kill -9 $pid 2>/dev/null ) &
    guard=$!
    ( usleep 1200000; cat /dev/fb0 > "fb-$mode-home.raw"; usleep 3300000; cat /dev/fb0 > "fb-$mode-hub.raw" ) &
    cap=$!
    wait $pid
    echo "exit $?"
    kill $guard $cap 2>/dev/null
    ls /tmp/funeos/funeos.hb /tmp/funeos/funeos.stop 2>/dev/null
done
