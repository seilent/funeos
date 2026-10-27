#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
cc=$cache/mips32el--musl--stable-2026.08-1/bin/mipsel-linux-gcc
out=$repo/player/out/net
bench=${FUNEOS_WIFI_BENCH:-$repo/bench/out/wifiprobe}
D=/usr/data/mnt/sd_0/funeos/wifiprobe
play=${FUNEOS_PLAYER_OUT:-$repo/player/out}/v1/audio/v1/mips/funeos-play
flac=${FUNEOS_WIFI_FLAC:-$repo/bench/out/a96.flac}
lock=/tmp/funeos-devlock
me=${FUNEOS_DEVLOCK_OWNER:-wifiprobe}
. "$repo/player/dev/boardid.sh"

serial() {
    adb devices -l | awk '$1 ~ /^(fune_v1|funeos_v1|ingenic)_/ && $2 == "device" {print $1; exit}'
}

take() {
    if mkdir "$lock" 2> /dev/null; then
        echo "$me $$" > "$lock/owner"
        trap 'rm -rf "$lock"' EXIT
    elif [[ $(cat "$lock/owner" 2> /dev/null) != "$me"* ]]; then
        echo "device lock held by $(cat "$lock/owner" 2> /dev/null)" >&2
        exit 75
    fi
}

a() {
    adb -s "$S" "$@" < /dev/null
}

push() {
    mkdir -p "$out"
    "$cc" -O2 -static -Wall -Wextra -o "$out/wpaprobe" "$here/wpaprobe.c"
    "${cc%gcc}strip" "$out/wpaprobe"
    a shell "mkdir -p $D/out"
    a push "$out/wpaprobe" "$repo/build/x1600/rootfs/usr/libexec/funeos-wifi/funeos-wifi" \
        "$repo/build/x1600/rootfs/usr/libexec/funeos-wifi/udhcpc.script" "$here/wifi-probe.sh" "$D/" > /dev/null
    [[ -f $play ]] && a push "$play" "$D/" > /dev/null
    [[ $(a shell "[ -f $D/a96.flac ] && echo yes" < /dev/null) == yes* ]] || a push "$flac" "$D/" > /dev/null
    a shell "chmod 755 $D/wpaprobe $D/funeos-play 2>/dev/null; ls -l $D"
}

probe() {
    local p=$1 log want fail=0 n=0
    shift
    log=$D/out/$p.log
    rm -f "$bench/.ack"
    a shell "rm -f $D/out/want $D/out/ack $log; cd $D && FUNEOS_WIFI_ACK=1 sh -c 'nohup setsid sh wifi-probe.sh $p $* > $log 2>&1 < /dev/null &'; sleep 1"
    while :; do
        sleep 1
        n=$((n + 1))
        if ! want=$(timeout 10 adb -s "$S" shell "cat $D/out/want 2>/dev/null || echo -; tail -n 1 $log" < /dev/null | tr -d '\r'); then
            fail=$((fail + 1))
            echo "adb failed at ${n} s ($fail)" | tee -a "$bench/$p.adb"
            (( fail < 60 )) && continue
            echo "adb gone, stop" >&2
            exit 1
        fi
        w=$(echo "$want" | head -n 1)
        if [[ $w != - && $w != "$(cat "$bench/.ack" 2> /dev/null)" ]]; then
            a shell "echo '$w' > $D/out/ack" < /dev/null
            echo "$w" > "$bench/.ack"
        fi
        grep -q 'PROBE END' <<< "$want" && break
    done
    rm -rf "$bench/$p-pull"
    a pull "$D/out" "$bench/$p-pull" > /dev/null
    a shell "rm -rf $D/out/*" < /dev/null
    echo "adb polls $n, failures $fail" >> "$bench/$p-pull/$p.log"
    tail -n 3 "$bench/$p-pull/$p.log"
}

take
S=${ANDROID_SERIAL:-$(serial)}
[[ -n $S ]] || { echo "no V1 on adb" >&2; exit 1; }
id=$(a shell "$boardid" | tr -d '\r' | head -n 1)
[[ $id == v1 ]] || { echo "$S is board '$id', not a V1" >&2; exit 1; }
mkdir -p "$bench"
case ${1:-} in
    push) push ;;
    clean) a shell "rm -rf $D" ;;
    p*) probe "$@" ;;
    *) echo "usage: run.sh push|clean|PROBE [ARGS]" >&2; exit 2 ;;
esac
