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
restore() {
    [ -n "$pp" ] && kill -9 "$pp" 2> /dev/null
    if [ $stopped = 1 ]; then
        if grep -q '"volume":' "$st" 2> /dev/null; then
            sed -i 's/"volume":[[:space:]]*[0-9]*/"volume":0/' "$st"
            grep -q '"volume":0[,}]' "$st" || echo "RESULT ramp volume 0 not read back from $st"
        fi
        /usr/bin/funeos.sh restart
    fi
    rm -rf /tmp/funeos-devlock
    echo "RAMPDONE player $(pidof funeos)"
    return 0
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
