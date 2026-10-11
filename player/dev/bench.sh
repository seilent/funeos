#!/bin/sh
cd "$(dirname "$0")" || exit 1
if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
    exit 75
fi
trap '/usr/bin/funeos.sh restart; rm -rf /tmp/funeos-devlock' EXIT
trap 'exit 1' HUP INT TERM
echo player-bench > /tmp/funeos-devlock/owner
bin=${BIN:-/data/funeos/dev/funeos}
[ -x "$bin" ] || bin=/usr/bin/funeos
/usr/bin/funeos.sh stop
mkdir -p /tmp/funeos-bench
secs=${SECS:-30}
grab() {
    usleep $(($1 * 1000))
    rm -f /tmp/funeos-bench/funeos.fb
    kill -USR1 $pid
    n=0
    while [ ! -e /tmp/funeos-bench/funeos.fb ] && [ $n -lt 40 ]; do
        usleep 50000
        n=$((n + 1))
    done
    mv /tmp/funeos-bench/funeos.fb "fb-$2-$3.raw"
}
for mode in ${MODES:-warp+kick copy+kick direct+kick}; do
    echo "== $mode"
    FD_PRESENT=$mode FUNEOS_NO_SCAN=1 FUNEOS_AUTO=${CYCLES:-2} FUNEOS_SECS=$secs FUNEOS_RUN_DIR=/tmp/funeos-bench \
        "$bin" &
    pid=$!
    ( sleep $((secs + 5)); kill -9 $pid 2>/dev/null ) &
    guard=$!
    ( grab 1200 "$mode" home; grab 4800 "$mode" list; grab 1300 "$mode" fling; grab 1300 "$mode" t14; \
        grab 1400 "$mode" t13; grab 1400 "$mode" t12 ) &
    cap=$!
    wait $pid
    echo "exit $?"
    kill $guard $cap 2>/dev/null
done
