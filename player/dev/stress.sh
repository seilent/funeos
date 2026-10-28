#!/bin/sh
cd "$(dirname "$0")" || exit 1
mode=${MODE:-none}
lib=${LIB:-10k}
secs=${SECS:-1800}
[ "$mode" = soak ] && secs=${SECS:-7200}
every=${EVERY:-10}
fill=${FILL:-1}
tree=/mnt/sd_0/.funeos-stress
art=/mnt/sd_0/.funeos-stress-art
data=/data/funeos-stress
run=/tmp/funeos-stress
flac=${FLAC:-$PWD/a96.flac}
eq=${EQ:-$PWD/eq10.txt}
cover=${COVER:-$PWD/cover.jpg}
big=${BIG:-}
xfade=${XFADE:-}
bin=${BIN:-$PWD/funeos}
[ -x "$bin" ] || bin=/usr/bin/funeos
case $mode in
    none | dac | ldac | phone | soak) ;;
    *) echo "MODE is none, dac, ldac, phone or soak"; exit 2 ;;
esac
case $xfade in
    "" | 0 | 1 | 2 | 3 | 5) ;;
    *) echo "XFADE is 0, 1, 2, 3 or 5"; exit 2 ;;
esac
case $lib in
    10k) artists=100 ;;
    50k) artists=500 ;;
    *) echo "LIB is 10k or 50k"; exit 2 ;;
esac
if [ "$mode" != none ] && [ -e /data/funeos/dev/noaudio ]; then
    echo "MODE=$mode plays audio: remove /data/funeos/dev/noaudio first"
    exit 2
fi
if [ "$mode" = dac ] || [ "$mode" = ldac ]; then
    [ -r "$flac" ] && [ -r "$eq" ] || { echo "need $flac and $eq"; exit 2; }
fi
[ "$mode" = soak ] && { [ -r "$flac" ] || { echo "need $flac"; exit 2; }; }
[ "$mode" = soak ] && [ "$fill" != 1 ] && { echo "MODE=soak needs FILL=1"; exit 2; }
[ -r "$cover" ] || { echo "need $cover"; exit 2; }
[ -z "$big" ] || [ -r "$big" ] || { echo "need $big"; exit 2; }
[ -r stress-sum.awk ] || { echo "need stress-sum.awk"; exit 2; }
if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
    exit 75
fi
pid=
cpid=
trap '[ -n "$pid" ] && kill $pid 2>/dev/null; [ -n "$cpid" ] && kill $cpid 2>/dev/null; rm -rf "$tree" "$art" "$data" "$run"; /usr/bin/funeos.sh restart; rm -rf /tmp/funeos-devlock' EXIT
trap 'exit 1' HUP INT TERM
echo "player-stress $mode $lib" > /tmp/funeos-devlock/owner
/usr/bin/funeos.sh stop
rm -rf "$tree" "$art" "$data" "$run"
mkdir -p "$data/eq" "$run"
./funeos-gen "$tree" $artists 10 10 "$cover" || exit 1
if [ -n "$big" ]; then
    one=$(find "$tree" -name cover.jpg | head -n 1)
    cp "$big" "$one" || exit 1
fi
[ -r /data/funeos/settings.ini ] && grep '^bt' /data/funeos/settings.ini > "$data/settings.ini"
[ -n "$xfade" ] && echo "crossfade=$xfade" >> "$data/settings.ini"
queue=$flac
if [ "$mode" = dac ] || [ "$mode" = ldac ] || [ "$mode" = soak ]; then
    cp "$flac" "$data/b.flac" || exit 1
    queue=$flac:$data/b.flac
fi
if [ "$mode" = dac ] || [ "$mode" = ldac ]; then
    cp "$eq" "$data/eq/stress.txt"
    echo "eqHeadphones=$data/eq/stress.txt" >> "$data/settings.ini"
    echo "eqBluetooth=$data/eq/stress.txt" >> "$data/settings.ini"
fi
sync
echo 3 > /proc/sys/vm/drop_caches
out=stress-$mode-$lib
cycles=$((secs * 10 / 126 + 1))
set -- FUNEOS_LOG_INFO=1 FUNEOS_LIBRARY_ROOT="$tree" FUNEOS_DATA_DIR="$data" FUNEOS_ART_DIR="$art" \
    FUNEOS_RUN_DIR="$run" FUNEOS_REQUIRE_MOUNT=0 FUNEOS_SECS=$secs
[ "$mode" = soak ] || set -- "$@" FUNEOS_AUTO=$cycles FUNEOS_AUTO_ALBUMS=1
[ "$fill" = 1 ] && set -- "$@" FUNEOS_FILLCAPS=1
case $mode in
    none) set -- "$@" FUNEOS_NO_AUDIO=1 ;;
    dac) set -- "$@" FUNEOS_PLAY="$queue" ;;
    ldac) set -- "$@" FUNEOS_SYS=1 FUNEOS_PLAY="$queue" ;;
    phone) set -- "$@" FUNEOS_SYS=1 FUNEOS_BT_SCOPE=1 ;;
    soak) set -- "$@" FUNEOS_PLAY="$queue" ;;
esac
echo "stress $mode $lib, $secs s, $cycles cycles, fill $fill, crossfade ${xfade:-default}${xfade:+ s}, $bin" > "$out.txt"
[ -n "$big" ] && echo "big cover $(wc -c < "$big") B in ${one#$tree/}" >> "$out.txt"
mkfifo "$run/log" || exit 1
cat "$run/log" > "$out.log" &
cpid=$!
env "$@" "$bin" > "$run/log" 2>&1 &
pid=$!
if [ "$mode" = phone ]; then
    i=0
    while ! grep -q 'funeos: bluetooth receive' "$out.log"; do
        i=$((i + 1))
        if [ $i -gt 60 ]; then
            echo "no phone stream" | tee -a "$out.txt"
            exit 1
        fi
        sleep 1
    done
fi
: > "$out.samples"
t0=$(cut -d' ' -f1 /proc/uptime)
scan=
while [ -d /proc/$pid ] && [ "$(cut -d' ' -f3 /proc/$pid/stat)" != Z ]; do
    up=$(cut -d' ' -f1 /proc/uptime)
    if [ -z "$scan" ] && grep -q 'funeos: library snapshot' "$out.log"; then
        scan=$(awk -v a="$t0" -v b="$up" 'BEGIN {printf "%.0f", b - a}')
        echo "first scan done within $scan s" >> "$out.txt"
    fi
    if [ "$mode" = soak ] && [ -z "$dark" ] && grep -q 'funeos: mem fill done' "$out.log"; then
        t=$(sed -n 's/.* tiles \([0-9]*\) .*/\1/p' "$run/funeos.mem" 2>/dev/null)
        steady=$((${steady:-0} + 1))
        if [ "$steady" -ge 3 ]; then
            k='\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\001\000\164\000'
            s='\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'
            printf "$k\\001\\000\\000\\000$s$k\\000\\000\\000\\000$s" > /dev/input/event0
            dark=$up
            echo "screen off by one KEY_POWER press at $dark, 3 samples after the fill was done, the tiles at $t kB" \
                >> "$out.txt"
        fi
    fi
    {
        echo "U $up"
        head -n 1 /proc/stat
        grep '^MemFree:' /proc/meminfo
        for t in /proc/$pid/task/*; do
            echo "T $(cat "$t/stat" 2>/dev/null)"
        done
        echo "A funeos $(awk '/^Anonymous:/ {s += $2} END {print s + 0}' /proc/$pid/smaps 2>/dev/null)"
        [ -r "$run/funeos.mem" ] && echo "L $(cat "$run/funeos.mem")"
        for n in bluetoothd bluealsad dbus-daemon hciattach; do
            for p in $(pidof $n); do
                echo "P $n $p $(cut -d' ' -f14,15,12 /proc/$p/stat 2>/dev/null)"
                echo "A $n $(awk '/^Anonymous:/ {s += $2} END {print s + 0}' /proc/$p/smaps 2>/dev/null)"
            done
        done
        [ "$mode" = dac ] && echo "V $(amixer cget name='Left Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p')"
    } >> "$out.samples"
    sleep "$every"
done
wait $pid
rc=$?
wait $cpid
echo "exit $rc" >> "$out.txt"
awk -v mode="$mode" -v lib="$lib" -v t0="$t0" -v hz=100 -v scan="${scan:-0}" -f stress-sum.awk "$out.samples" \
    >> "$out.txt"
x=$(grep 'funeos: xruns ' "$out.log" | tail -n 1 | awk '{print $3}')
if [ "$mode" = none ]; then
    echo "xruns: no audio" >> "$out.txt"
else
    echo "gate 0 xruns: ${x:-0} $([ "${x:-0}" = 0 ] && echo pass || echo FAIL)" >> "$out.txt"
fi
vols=$(grep 'funeos: volume ' "$out.log" | awk '{print $3}' | sort -u | tr '\n' ' ')
if [ "$mode" != none ]; then
    echo "gate volume unchanged by the walk: ${vols:-none logged} $([ "$(echo $vols | wc -w)" = 1 ] && echo pass || echo FAIL)" >> "$out.txt"
fi
grep -c 'funeos: library snapshot' "$out.log" | sed 's/^/library snapshots: /' >> "$out.txt"
grep 'funeos: library snapshot' "$out.log" | head -n 1 >> "$out.txt"
grep 'funeos: mem fill' "$out.log" | head -n 2 >> "$out.txt"
[ "$mode" = none ] || grep -c 'funeos: crossfade [0-9]* started' "$out.log" | sed 's/^/crossfades: /' >> "$out.txt"
grep 'funeos: exit' "$out.log" | tail -n 1 >> "$out.txt"
cat "$out.txt"
