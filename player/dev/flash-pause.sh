#!/bin/sh

r=${FUNEOS_ROOT:-}
[ -n "$r" ] || PATH=/sbin:/usr/sbin:/bin:/usr/bin
d=$r/data/funeos
t=$r/tmp/funeos
h=${2:-}
pz=
term=0

say() {
    echo "flashpause: $*"
}

gone() {
    u=$(sh "$h" unit light 2> /dev/null)
    printf '%s\n' "$u" | grep -qx 'launcher no' && printf '%s\n' "$u" | grep -qx 'player none'
}

started() {
    sh "$h" unit light 2> /dev/null | grep -q '^player [0-9]' && [ -e "$t/funeos.home" ]
}

zero() {
    if [ -f "$d/state.json" ]; then
        sed 's/"status" *: *"playing"/"status":"paused"/' "$d/state.json" > "$d/state.json.tmp" &&
            mv -f "$d/state.json.tmp" "$d/state.json" || return 1
    fi
    sh "$h" vol0 > /dev/null 2>&1
}

start_as() {
    if (unset FUNEOS_FLOCK FUNEOS_FATCK FUNEOS_BOUNDED; "$r/usr/bin/funeos.sh" restart < /dev/null > /dev/null 2>&1); then
        echo restarted
    else
        echo "restart failed, exit $?"
    fi
}

unpause() {
    pz=
    if zero; then
        sync
        say "the pause did not end, funeos $(start_as)"
        return 0
    fi
    rm -f "$d/state.json.tmp"
    sync
    say "the pause did not end, state.json volume and headsetVolume 0 not read back, funeos left stopped"
}

fin() {
    [ -z "$pz" ] || unpause
}

pause() {
    i=0 w="state.json status paused, volume and headsetVolume 0 read back"
    [ $term = 0 ] || return 1
    k0=$(cat "$r/proc/sys/kernel/tainted" 2> /dev/null)
    m0=$(dmesg 2> /dev/null | sed -n '$s/^\[ *\([0-9.]*\)\].*/\1/p')
    pz=run
    "$r/usr/bin/funeos.sh" stop < /dev/null > /dev/null 2>&1
    until gone; do
        [ $term = 0 ] || { pz=; say "stopped before funeos was gone, state.json left as it is"; return 3; }
        [ $i -lt 120 ] || { pz=; say "funeos still runs 120 s after the stop, state.json left as it is"; return 3; }
        sleep 1
        i=$((i + 1))
    done
    if ! zero; then
        pz=
        rm -f "$d/state.json.tmp"
        sync
        say "state.json volume and headsetVolume 0 not read back, funeos left stopped"
        return 3
    fi
    sync
    x=$(start_as)
    pz=
    [ "$x" = restarted ] || { say "$w, funeos $x"; return 3; }
    i=0
    until started; do
        [ $term = 0 ] || { say "$w, funeos restarted, stopped before its start marks"; return 3; }
        [ $i -lt 120 ] || { say "$w, funeos restarted, no start marks 120 s after it"; return 3; }
        sleep 1
        i=$((i + 1))
    done
    k=$(cat "$r/proc/sys/kernel/tainted" 2> /dev/null)
    case $k in '' | *[!0-9]*) say "$w, funeos restarted, tainted not read after it"; return 3 ;; esac
    case $k0 in '' | *[!0-9]*) k0=0 ;; esac
    o=$(dmesg 2> /dev/null | awk -v u="${m0:-0}" '/Oops|WARNING|cut here/ { t = $0; sub(/^\[ */, "", t); sub(/\].*/, "", t); if (t + 0 > u) n++ } END { print n + 0 }')
    if [ $((k & ~k0 & 640)) != 0 ] || [ "$o" != 0 ]; then
        say "$w, funeos restarted, tainted $k (was $k0 before the stop), $o Oops or WARNING lines since the pause began"
        return 3
    fi
    say "$w, funeos $x"
    return 0
}

[ $# = 2 ] && [ "$1" = pause ] && [ -f "$h" ] || { echo "usage: sh flash-pause.sh pause HELPER" >&2; echo "cardfw: end pause rc 2"; exit 2; }
trap fin EXIT
trap 'term=1' HUP INT TERM
rc=0
pause || rc=$?
fin
echo "cardfw: end pause rc $rc"
exit $rc
