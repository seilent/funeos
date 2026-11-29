#!/bin/sh
cd "$(dirname "$0")" || exit 1
bin=${RAMP_BIN:-./funeos-glesprobe}
st=/data/funeos/state.json
[ -x "$bin" ] || { echo "RESULT ramp no $bin"; exit 1; }
if ! mkdir /tmp/funeos-devlock 2> /dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2> /dev/null)"
    exit 75
fi
stopped=0
pp=""
kt0=$(cat /proc/sys/kernel/tainted 2> /dev/null)
kd0=$(dmesg 2> /dev/null | wc -l)
marks() {
    i=0
    while [ $i -lt 120 ]; do
        pidof funeos > /dev/null && [ -e /tmp/funeos/funeos.home ] &&
            [ "$(cat /tmp/funeos/funeos.mode 2> /dev/null)" = normal ] && return 0
        sleep 1
        i=$((i + 1))
    done
    echo "RESULT ramp no start marks after 120 s: pid '$(pidof funeos)', mode '$(cat /tmp/funeos/funeos.mode 2> /dev/null)'"
    return 1
}
kernel_ok() {
    kt=$(cat /proc/sys/kernel/tainted 2> /dev/null)
    kl=$(dmesg 2> /dev/null | tail -n +$((kd0 + 1)))
    oops=$(printf '%s\n' "$kl" | grep -c -E 'Oops|BUG:|Internal error')
    warn=$(printf '%s\n' "$kl" | grep -c 'cut here')
    kw=unread
    [ -n "$kt" ] && kw=$(((kt >> 9) & 1))
    echo "RESULT ramp kernel tainted ${kt0:-unread} to ${kt:-unread} (W $kw), $oops oops and $warn warnings since the start"
    [ -n "$kt" ] && [ -n "$kt0" ] || return 1
    [ "$oops" = 0 ] || return 1
    [ $((kt & 128)) = 0 ] || [ $((kt0 & 128)) != 0 ]
}
restore() {
    [ -n "$pp" ] && kill -9 "$pp" 2> /dev/null
    held=0
    if [ $stopped = 1 ]; then
        if grep -q '"volume":' "$st" 2> /dev/null; then
            sed -i 's/"volume":[[:space:]]*[0-9]*/"volume":0/' "$st"
            grep -q '"volume":0[,}]' "$st" || echo "RESULT ramp volume 0 not read back from $st"
        fi
        /usr/bin/funeos.sh restart || held=1
        [ $held = 1 ] || marks || held=1
    fi
    [ $held = 1 ] || kernel_ok || held=1
    if [ $held = 0 ]; then
        rm -rf /tmp/funeos-devlock
        echo "RAMPDONE player $(pidof funeos)"
        return 0
    fi
    if /usr/bin/funeos.sh stop; then
        echo "RAMPHOLD funeos stopped, /tmp/funeos-devlock kept for the owner: the end is not proven"
    else
        echo "RAMPHOLD the stop failed, funeos pid '$(pidof funeos)', /tmp/funeos-devlock kept for the owner: the end is not proven"
    fi
    exit 3
}
trap restore EXIT
trap 'exit 1' HUP INT TERM
echo a105-ramp > /tmp/funeos-devlock/owner
stopped=1
/usr/bin/funeos.sh stop
i=0
while { pidof funeos > /dev/null || pidof funeos-gl > /dev/null; } && [ $i -lt 20 ]; do
    sleep 1
    i=$((i + 1))
done
if pidof funeos > /dev/null || pidof funeos-gl > /dev/null; then
    echo "RESULT ramp funeOS still up after $i s, not probed"
    exit 1
fi
"$bin" /vendor/lib64 ramp &
pp=$!
i=0
while kill -0 "$pp" 2> /dev/null && [ $i -lt 60 ]; do
    sleep 1
    i=$((i + 1))
done
if kill -0 "$pp" 2> /dev/null; then
    kill -9 "$pp"
    echo "RESULT ramp killed after $i s"
fi
wait "$pp"
rc=$?
pp=""
echo "RESULT ramp exit $rc"
