#!/bin/sh
cd "$(dirname "$0")" || exit 1
bin=${BIN:-/data/funeos/dev/funeos}
[ -x "$bin" ] || bin=/usr/bin/funeos
tr -d '\000' 2> /dev/null < "$bin" | grep -q -F 'funeos: auto step' ||
    { echo "$bin runs no FUNEOS_AUTO steps (a FUNEOS_DEVCTL=0 build), not run"; exit 2; }
want=
read -r want 2> /dev/null < /etc/funeos/trust
if [ -n "$want" ] && [ "$bin" != /usr/bin/funeos ]; then
    got=$(tail -c 64 "$bin" 2> /dev/null | tail -n 1)
    case $got in
        "funeos-trust release" | "funeos-trust fwtest" | "funeos-trust testkey") ;;
        *) got=$(grep -x -F -e "funeos-trust release" -e "funeos-trust fwtest" -e "funeos-trust testkey" "$bin" 2> /dev/null) ;;
    esac
    got=${got#funeos-trust }
    case $got in
        release | fwtest | testkey) ;;
        '') got=none ;;
        *) got=mixed ;;
    esac
    if [ "$got" != "$want" ]; then
        if [ ! -f /data/funeos/dev/trustmix ] || [ -L /data/funeos/dev/trustmix ]; then
            echo "$bin trust $got on a $want image, not run; /data/funeos/dev/trustmix allows the mix"
            exit 2
        fi
        echo "$bin trust $got on a $want image, run under /data/funeos/dev/trustmix"
    fi
fi
if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
    exit 75
fi
trap '/usr/bin/funeos.sh restart; rm -rf /tmp/funeos-devlock' EXIT
trap 'exit 1' HUP INT TERM
echo player-bench > /tmp/funeos-devlock/owner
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
for mode in ${MODES:-warp+kick}; do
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
