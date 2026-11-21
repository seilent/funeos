#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
cc=$cache/mips32el--musl--stable-2026.08-1/bin/mipsel-linux-gcc
out=$repo/player/out/net
board=v1
[[ ${1:-} != v1 && ${1:-} != r1 ]] || { board=$1; shift; }
bench=${FUNEOS_WIFI_BENCH:-$repo/bench/out/wifiprobe/$board}
play=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$board/audio/$board/mips/funeos-play
flac=${FUNEOS_WIFI_FLAC:-$repo/bench/out/a96.flac}
lock=/tmp/funeos-devlock
me=${FUNEOS_DEVLOCK_OWNER:-wifiprobe}
[[ $me =~ ^[A-Za-z0-9._-]+$ ]] || { echo "run.sh: bad FUNEOS_DEVLOCK_OWNER '$me'" >&2; exit 2; }
. "$repo/player/dev/boards.sh"
board_facts "$board" || exit 1
board_facts "$board" "$(board_factspath)" || exit 1
mnt=$board_mount
[[ $mnt =~ ^/[A-Za-z0-9._/-]+$ ]] || { echo "run.sh: card mount '$mnt' of the $board, want an absolute path" >&2; exit 1; }
D=$mnt/funeos/wifiprobe

take() {
    local o
    o=$(a shell "umask 077; mkdir $lock 2>/dev/null && echo '$me $$' > $lock/owner && echo ok || cat $lock/owner 2>/dev/null; true" | tr -d '\r')
    if [[ $o == ok ]]; then
        trap 'a shell "rm -rf $lock" > /dev/null' EXIT
    elif [[ -z ${FUNEOS_DEVLOCK_OWNER:-} || $o != "$FUNEOS_DEVLOCK_OWNER" ]]; then
        echo "run.sh: device lock held by '$o'" >&2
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
    a shell "umask 077; mkdir -p $D/out"
    a push "$out/wpaprobe" "$repo/build/x1600/rootfs/usr/libexec/funeos-wifi/funeos-wifi" \
        "$repo/build/x1600/rootfs/usr/libexec/funeos-wifi/udhcpc.script" "$here/wifi-probe.sh" "$D/" > /dev/null
    [[ -f $play ]] && a push "$play" "$D/" > /dev/null
    [[ ! -f $flac || $(a shell "[ -f $D/a96.flac ] && echo yes" < /dev/null) == yes* ]] || a push "$flac" "$D/" > /dev/null
    a shell "chmod 755 $D/wpaprobe $D/funeos-play 2>/dev/null; ls -l $D"
}

probe() {
    local p=$1 log want fail=0 n=0
    shift
    log=$D/out/$p.log
    [[ -z $(a shell "pidof funeos; true" | tr -d '\r') ]] || { echo "run.sh: funeos runs on the $board, stop it first" >&2; exit 1; }
    rm -f "$bench/.ack"
    a shell "umask 077; rm -f $D/out/want $D/out/ack $log; cd $D && FUNEOS_WIFI_ACK=1 FUNEOS_WIFI_SD=$mnt sh -c 'nohup setsid sh wifi-probe.sh $p $* > $log 2>&1 < /dev/null &'; sleep 1"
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
            a shell "umask 077; echo '$w' > $D/out/ack" < /dev/null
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

board_find "$board" || exit 1
S=$board_unit
take
[[ $(a shell "grep -q ' $mnt ' /proc/mounts && echo mounted; true" | tr -d '\r') == mounted ]] ||
    { echo "run.sh: $mnt is not mounted on the $board" >&2; exit 1; }
mkdir -p "$bench"
case ${1:-} in
    push) push ;;
    clean) a shell "rm -rf $D" ;;
    p*) probe "$@" ;;
    *) echo "usage: run.sh [v1|r1] push|clean|PROBE [ARGS]" >&2; exit 2 ;;
esac
