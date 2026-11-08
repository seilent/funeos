#!/bin/sh
W=${WALK_DIR:-/data/local/tmp/funeos-walk}
D=/data/funeos
V=$D/dev
T=/tmp/funeos
G=$T/funeos.log
I=/etc/init.d/S92_03_start_music_player
O=${WALK_OWNER:-a105-walk}
S=$W/save
R=$W/run
C=/mnt/sd_0/.funeos
B=${WALK_BIN:-}
K=${WALK_KEYS:-1}
RT=${WALK_ROUTE:-walk}
CH=/sys/class/power_supply/bq25898-charger/online
LK=/tmp/funeos-devlock
mode=${1:-walk}
n=0
tid=100
own=0
fds=0
tripped=0
stopfail=0
saved=0
keep=0
tdown=0
held=""
wdn=0
fed=""
L=0
dm=0

say() { echo "$(cut -d' ' -f1 /proc/uptime) $*"; }

up_s() { cut -d. -f1 /proc/uptime; }

evdev() {
    grep -i -A6 "^N: Name=.*$1" /proc/bus/input/devices | grep -o 'event[0-9]*' | head -n 1
}

irq() {
    grep himax_tp /proc/interrupts | awk '{ s = 0; for (i = 2; i <= NF && $i ~ /^[0-9]+$/; i++) s += $i; print s; exit }'
}

feed() {
    [ -d "$T" ] || return 0
    wdn=$((wdn + 1))
    echo "walk $wdn" > "$T/funeos.wdfeed.tmp" && mv -f "$T/funeos.wdfeed.tmp" "$T/funeos.wdfeed" && fed=$(up_s)
}

quiet() {
    q0=$(irq)
    i=0
    while [ $i -lt "$1" ]; do
        sleep 1
        i=$((i + 1))
        [ "$(irq)" = "$q0" ] || return 1
    done
    return 0
}

gpu_state() {
    for g in gpufail gpu.pend; do
        if [ -e "$D/$g" ]; then
            echo "$g [$(tr '\n' ' ' < "$D/$g")]"
        else
            echo "$g absent"
        fi
    done
}

files() {
    for f in settings.ini state.json playlog.bin cardlog.bin; do
        echo "$f"
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        for f in queue.bin history.bin spot.json pins.bin; do
            echo "cards/$c/$f"
        done
    done
}

snapshot() {
    [ -e "$S/done" ] && [ ! -e "$S/trip.done" ] || return 0
    rm -rf "${S:?}/trip"
    mkdir -p "$S/trip"
    : > "$S/trip.absent"
    files | while read -r f; do
        if [ -e "$D/$f" ]; then
            case $f in */*) mkdir -p "$S/trip/${f%/*}" ;; esac
            cp -p "$D/$f" "$S/trip/$f"
        else
            echo "$f" >> "$S/trip.absent"
        fi
    done
    [ -e "$S/trip/state.json" ] && sed -i 's/"volume":[0-9]*/"volume":0/' "$S/trip/state.json"
    echo ok > "$S/trip.done"
    say "WALK_SNAPSHOT the save set as it was at the trip; settings, pins, history and queue changed after it stay"
}

save() {
    [ -e "$S/done" ] && { keep=1; say "WALK_STOP a save from an earlier walk is in $S, run: sh $0 restore"; return 1; }
    rm -rf "${S:?}"
    mkdir -p "$S/f"
    : > "$S/absent"
    for f in settings.ini state.json playlog.bin cardlog.bin; do
        if [ -e "$D/$f" ]; then
            cp -p "$D/$f" "$S/f/$f" || return 1
        else
            echo "$f" >> "$S/absent"
        fi
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        mkdir -p "$S/f/cards/$c"
        for f in queue.bin history.bin spot.json pins.bin; do
            if [ -e "$cd$f" ]; then
                cp -p "$cd$f" "$S/f/cards/$c/$f" || return 1
            else
                echo "cards/$c/$f" >> "$S/absent"
            fi
        done
    done
    : > "$S/dev"
    for x in noaudio nullsink log stepclock; do
        [ -e "$V/$x" ] && echo "$x" >> "$S/dev"
    done
    [ -d "$V" ] || : > "$S/nodev"
    gpu_state > "$S/gpu.before"
    : > "$S/cardmark"
    echo ok > "$S/done"
}

urgent() {
    say "WALK_URGENT $1; the watchdog may reset the unit from about uptime $((${fed:-${stop_at:-0}} + 70)) s (last feed plus 70 s)"
}

stop_player() {
    stop_at=$(up_s)
    "$I" stop
    i=0
    while pidof funeos > /dev/null && [ $i -lt 20 ]; do
        feed
        sleep 1
        i=$((i + 1))
    done
    feed
    ! pidof funeos > /dev/null
}

start_player() {
    "$I" start
    say "WALK_STOPSTART $(($(up_s) - stop_at)) s from stop to start"
    i=0
    while ! pidof funeos > /dev/null && [ $i -lt 10 ]; do
        feed
        sleep 1
        i=$((i + 1))
    done
    sleep 5
    pidof funeos > /dev/null
}

state_default() {
    printf '{"index":0,"position":0,"shuffle":false,"repeat":"off","status":"paused","queueRev":0,"volume":0}\n' > "$D/state.json"
}

walk_flags() {
    for x in noaudio nullsink log stepclock; do
        grep -Fqx "$x" "$S/dev" || rm -f "${V:?}/$x"
    done
    if [ -s "$S/madebin" ] && [ -f "$V/funeos" ] && [ "$(md5sum "$V/funeos" | cut -d' ' -f1)" = "$(cat "$S/madebin")" ]; then
        rm -f "${V:?}/funeos"
    fi
    [ -e "$S/nodev" ] && rmdir "$V" 2> /dev/null
    return 0
}

volume0() {
    if [ -e "$D/state.json" ]; then
        sed -i 's/"volume":[0-9]*/"volume":0/' "$D/state.json"
    else
        state_default
    fi
}

changed() {
    f=$1
    if [ -e "$D/$f" ]; then
        [ -e "$S/trip/$f" ] || return 0
        cmp -s "$D/$f" "$S/trip/$f" && return 1
        return 0
    fi
    grep -Fqx "$f" "$S/trip.absent" && return 1
    return 0
}

person() {
    case $1 in settings.ini | */pins.bin | */history.bin | */queue.bin) return 0 ;; esac
    return 1
}

stash() {
    mkdir -p "${2%/*}" || return 1
    if [ "$3" = mv ]; then
        mv "$1" "$2" || return 1
    else
        cp -p "$1" "$2" || return 1
    fi
    case $2 in */state.json) sed -i 's/"volume":[0-9]*/"volume":0/' "$2" ;; esac
    return 0
}

walk_keys() {
    for k in autoNowPlaying saverMode saverDelay saverSeconds screenOffSeconds; do
        sed -i "/^$k=/d" "$D/settings.ini" || return 1
        grep "^$k=" "$S/f/settings.ini" 2> /dev/null >> "$D/settings.ini"
    done
    return 0
}

restore() {
    [ -e "$S/done" ] || { say "WALK_RESTORE nothing saved in $S"; return 0; }
    if [ $stopfail = 1 ]; then
        urgent "funeos did not stop"
        say "WALK_STOP the walk's stop failed before any change, no second stop; the fresh save is dropped"
        rm -rf "${S:?}"
        return 0
    fi
    if ! stop_player; then
        urgent "funeos did not stop"
        snapshot
        walk_flags
        rm -f "${S:?}/madebin" "${S:?}/nodev"
        printf 'noaudio\nnullsink\nlog\nstepclock\n' > "$S/dev"
        volume0
        say "WALK_URGENT restore stop failed: the walk's dev binary and flags are removed so a reset boots the image binary, state.json volume 0, nothing else copied; the save and the lock stay; after the reset run: sh $0 restore"
        return 2
    fi
    ok=1
    KP=$W/kept/$(date +%Y%m%d-%H%M%S)
    if [ -e "$S/applied" ]; then
        say "WALK_RESTORE an earlier incomplete restore applied this save: no copies, only the flags, the binary and the volume"
    else
        files > "$S/set"
        while read -r f; do
            if [ -e "$S/trip.done" ] && changed "$f"; then
                if person "$f"; then
                    [ "$f" = settings.ini ] && [ -e "$D/settings.ini" ] && { walk_keys || ok=0; }
                    if [ -e "$S/f/$f" ]; then
                        stash "$S/f/$f" "$KP/save/$f" mv || ok=0
                        say "WALK_KEPT $f changed after the trip, kept as it is; its copy from before the walk is in $KP/save/$f"
                    else
                        say "WALK_KEPT $f changed after the trip, kept as it is"
                    fi
                    continue
                fi
                if [ -e "$D/$f" ]; then
                    stash "$D/$f" "$KP/after/$f" cp || ok=0
                    say "WALK_KEPT $f changed after the trip and comes back from the save; its copy from after the trip is in $KP/after/$f"
                fi
            fi
            if [ -e "$S/f/$f" ]; then
                [ -d "$D/${f%/*}" ] || [ "${f%/*}" = "$f" ] || continue
                cp -p "$S/f/$f" "$D/$f" || ok=0
            elif grep -Fqx "$f" "$S/absent"; then
                if [ "$f" = state.json ]; then
                    state_default || ok=0
                else
                    rm -f "${D:?}/$f"
                fi
            fi
        done < "$S/set"
    fi
    walk_flags
    volume0 || ok=0
    start_player || ok=0
    if [ $ok = 1 ] && [ -e "$S/applied" ]; then
        if stash "$S/f" "$KP/save" mv; then
            say "WALK_KEPT the save the incomplete restore applied is in $KP/save"
        else
            ok=0
        fi
    fi
    if [ $ok = 1 ]; then
        rm -rf "${S:?}"
        say "WALK_RESTORED player $(pidof funeos) $(grep -o '"volume":[0-9]*' "$D/state.json" 2> /dev/null) dev [$(ls "$V" 2>&1)]"
        return 0
    fi
    snapshot
    echo ok > "$S/applied"
    pidof funeos > /dev/null || urgent "funeos is not running after the restore"
    say "WALK_STOP restore incomplete (a copy or the start failed): the save is marked applied, so a later restore copies nothing and only puts back the flags, the binary and the volume; the save and the lock stay in $S"
    return 1
}

changes() {
    [ -e "$S/gpu.before" ] || return 0
    gpu_state > "$S/gpu.after"
    if cmp -s "$S/gpu.before" "$S/gpu.after"; then
        say "WALK_GPU unchanged: $(tr '\n' ';' < "$S/gpu.after")"
    else
        say "WALK_GPU CHANGED: before $(tr '\n' ';' < "$S/gpu.before") after $(tr '\n' ';' < "$S/gpu.after")"
    fi
    if [ -d "$C" ]; then
        find "$C" -type f -newer "$S/cardmark" > "$S/card.changed" 2> /dev/null
        if [ -s "$S/card.changed" ]; then
            say "WALK_CARD CHANGED: $(wc -l < "$S/card.changed") files under $C newer than the save: $(head -n 5 "$S/card.changed" | tr '\n' ' ')"
        else
            say "WALK_CARD unchanged under $C"
        fi
    else
        say "WALK_CARD no $C"
    fi
}

release() {
    [ $fds = 1 ] || return 0
    if [ $tdown = 1 ]; then
        printf "$GU" >&3
        tdown=0
    fi
    for h in $held; do
        E=""
        rec 1 "${h#*:}" 0
        rec 0 0 0
        printf "$E" >&"${h%%:*}"
    done
    held=""
}

wait_quiet() {
    wp=""
    while ! quiet 60; do
        if [ -z "$wp" ] || [ $(($(up_s) - wp)) -ge 60 ]; then
            say "WALK_WAIT the touch IRQ moved in the last 60 s, someone is on the unit; the lock stays, noaudio and nullsink stay on so no PCM can open; waiting for 60 quiet seconds"
            wp=$(up_s)
        fi
    done
    say "WALK_QUIET 60 s without a touch"
    return 0
}

walk_alive() {
    [ "$1" != $$ ] && [ -r "/proc/$1/cmdline" ] && tr '\0' ' ' < "/proc/$1/cmdline" | grep -q 'a105-walk\.sh'
}

fin() {
    trap ':' INT TERM HUP
    release
    [ $dm = 1 ] && umount /sys/kernel/debug && dm=0
    exec 3>&- 4>&- 5>&-
    fds=0
    hold_lock=0
    if [ $own = 1 ]; then
        changes
        if [ -n "$I0" ] && [ "$(irq)" != "$I0" ] && [ $tripped = 0 ]; then
            tripped=1
            say "WALK_TOUCH the touch IRQ moved since the baseline ($I0 to $(irq))"
        fi
        if [ $saved = 1 ]; then
            if [ $stopfail = 1 ] || ! pidof funeos > /dev/null; then
                [ $tripped = 1 ] && say "WALK_NOTE funeos is down or did not stop: no trip snapshot and no touch wait, the restore runs now"
            elif [ $tripped = 1 ]; then
                snapshot
                wait_quiet
            fi
            restore || hold_lock=1
        elif [ $keep = 1 ]; then
            hold_lock=1
        fi
        if [ $hold_lock = 1 ]; then
            say "WALK_LOCKED $LK stays with owner $O while walk state is on the unit"
        elif [ "$(cat "$LK/owner" 2> /dev/null)" = "$O" ] && [ "$(cat "$LK/pid" 2> /dev/null)" = $$ ]; then
            rm -rf "${LK:?}"
        fi
    fi
    echo WALKDONE
    return 0
}

Z='\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'

ob() { E="$E\\$((($1 >> 6) & 3))$((($1 >> 3) & 7))$(($1 & 7))"; }

rec() {
    E="$E$Z"
    ob $(($1 & 255))
    ob $((($1 >> 8) & 255))
    ob $(($2 & 255))
    ob $((($2 >> 8) & 255))
    v=$(($3 & 0xffffffff))
    ob $((v & 255))
    ob $(((v >> 8) & 255))
    ob $(((v >> 16) & 255))
    ob $(((v >> 24) & 255))
}

cs() { echo "${1%.*}${1#*.}"; }

guard() {
    [ "$(irq)" = "$I0" ] && return 0
    say "WALK_STOP human touch, irq $I0 to $(irq), injection stopped"
    tripped=1
    snapshot
    exit 3
}

start_at() {
    tid=$((tid + 1))
    [ -n "$3" ] && tid=$3
    E=""
    rec 3 47 0
    rec 3 57 $tid
    rec 3 53 "$1"
    rec 3 54 "$2"
    rec 1 330 1
    rec 0 0 0
    GD=$E
    GM=""
}

move_to() {
    E=""
    rec 3 53 "$1"
    [ -n "$2" ] && rec 3 54 "$2"
    rec 0 0 0
    GM="$GM $E"
}

send() {
    guard
    g=$1
    nm=0
    tdown=1
    printf "$GD" >&3
    read -r t0 rest < /proc/uptime
    for m in $GM; do
        usleep $((g * 1000))
        printf "$m" >&3
        nm=$((nm + 1))
        [ $nm = 1 ] && read -r t1 rest < /proc/uptime
        g=$2
    done
    usleep $((g * 1000))
    printf "${4:-$GU}" >&3
    read -r t2 rest < /proc/uptime
    tdown=0
    if [ $nm = 0 ]; then
        say "WALK_TIME $3: down to up $((($(cs "$t2") - $(cs "$t0")) * 10)) ms, want $1"
    else
        say "WALK_TIME $3: down to first move $((($(cs "$t1") - $(cs "$t0")) * 10)) ms, want $1; down to up $((($(cs "$t2") - $(cs "$t0")) * 10)) ms, want $(($1 + nm * $2)); $nm moves"
    fi
}

tap() {
    start_at "$1" "$2"
    move_to $(($1 + 1)) "$2"
    move_to "$1" "$2"
    send 14 14 "tap $1 $2"
}

cancel() {
    start_at "$1" "$2"
    move_to $(($1 + 90)) "$2"
    send 300 16 "cancel $1 $2"
}

hold() {
    start_at "$1" "$2"
    send "$3" 0 "hold $1 $2"
}

swipe() {
    x0=$1 y0=$2 x1=$3 y1=$4 k=$5 ms=${6:-14}
    start_at "$x0" "$y0"
    i=1
    while [ $i -le "$k" ]; do
        move_to $((x0 + (x1 - x0) * i / k)) $((y0 + (y1 - y0) * i / k))
        i=$((i + 1))
    done
    send "$ms" "$ms" "swipe $x0 $y0 $x1 $y1"
}

key() {
    E=""
    rec 1 "$2" 1
    rec 0 0 0
    kp=$E
    E=""
    rec 1 "$2" 0
    rec 0 0 0
    kr=$E
    guard
    held="$1:$2"
    printf "$kp" >&"$1"
    read -r t0 rest < /proc/uptime
    usleep $((${3:-60} * 1000))
    printf "$kr" >&"$1"
    read -r t2 rest < /proc/uptime
    held=""
    say "WALK_TIME key $2: press to release $((($(cs "$t2") - $(cs "$t0")) * 10)) ms, want ${3:-60}"
}

frames() {
    sz=$(wc -c < "$G" 2> /dev/null || echo 0)
    if [ "$sz" -ge "$L" ]; then
        tail -c +$((L + 1)) "$G"
    else
        tail -c +$((L + 1)) "$G.1" 2> /dev/null
        cat "$G"
    fi | grep -a "funeos: frames "
    L=$sz
}

shot() {
    name=$1 page=$2 over=${3:-none} pivot=${4:--} screen=${5:-on} settle=${6:-${WALK_SETTLE_MS:-2000}}
    n=$((n + 1))
    k=$(printf '%02d' $n)
    usleep $((settle * 1000))
    rm -f "${T:?}/funeos.state"
    kill -USR1 "$(pidof funeos)"
    i=0
    while [ ! -s "$T/funeos.state" ] && [ $i -lt 30 ]; do
        usleep 100000
        i=$((i + 1))
    done
    st=$(cat "$T/funeos.state" 2> /dev/null)
    cp "$T/funeos.fb" "$R/$k-$name.fb" 2> /dev/null
    echo "$st" > "$R/$k-$name.state"
    frames > "$R/$k-$name.frames"
    say "STEP $k $name: $st"
    sed 's/^/  /' "$R/$k-$name.frames"
    for want in "page $page" "overlay $over" "screen $screen" "saver off"; do
        case " $st " in *" $want "*) ;; *) say "WALK_STOP $name: want $want"; exit 4 ;; esac
    done
    [ "$pivot" = - ] && return 0
    case " $st " in *" pivot $pivot "*) ;; *) say "WALK_STOP $name: want pivot $pivot"; exit 4 ;; esac
}

pcm_closed() {
    np=0
    for f in /proc/asound/card1/pcm*p/sub0/status; do
        [ -e "$f" ] || continue
        np=$((np + 1))
        [ "$(cat "$f")" = closed ] || { say "WALK_STOP PCM open: $f reads $(head -n 1 "$f")"; exit 4; }
    done
    [ $np -gt 0 ] || { say "WALK_STOP no /proc/asound/card1/pcm*p/sub0/status to check"; exit 4; }
    return 0
}

cable() {
    [ "$(cat "$CH" 2> /dev/null)" = 1 ] || { say "WALK_STOP charger offline ($CH reads $(cat "$CH" 2> /dev/null)), no power tap"; exit 4; }
}

outside() {
    set -- $(sed -n 's/.* rect \([0-9]*\) \([0-9]*\) \([0-9]*\) \([0-9]*\)$/\1 \2 \3 \4/p' "$R/$(printf '%02d' $n)-$1.state")
    [ $# = 4 ] || { say "WALK_STOP no overlay rect in the state line"; exit 4; }
    ox=360
    if [ "$2" -gt 240 ]; then
        oy=$(($2 / 2))
    elif [ "$4" -lt 1040 ]; then
        oy=$((($4 + 1238) / 2))
    else
        say "WALK_STOP no safe point outside the overlay rect $1 $2 $3 $4"
        exit 4
    fi
}

pivot_now() { sed -n 's/.* pivot \([0-9]*\) .*/\1/p' "$R/$(printf '%02d' $n)-$1.state"; }

qp_is() {
    case " $(cat "$R/$(printf '%02d' $n)-$1.state" 2> /dev/null) " in
    *" qp $2 "*) ;;
    *) say "WALK_STOP $1: want qp $2"; exit 4 ;;
    esac
}

wake() {
    rm -f "${T:?}/funeos.state"
    kill -USR1 "$(pidof funeos)"
    sleep 1
    case " $(cat "$T/funeos.state" 2> /dev/null) " in
    *" screen off "*)
        cable
        key 5 116 80
        sleep 2
        I0=$(irq)
        say "WALK_WAKE power tap, the screen was off"
        ;;
    esac
}

walk() {
    wake
    shot start home
    swipe 360 900 360 600 6
    shot home-drag home
    swipe 150 1000 600 1000 16
    shot t6-open home
    qp_is t6-open front
    swipe 600 1000 150 1000 16
    shot t6-close home
    qp_is t6-close rest
    tap 400 120
    shot t2-hub hub
    p=$(pivot_now t2-hub)
    [ "$p" -lt 5 ] || { say "WALK_STOP hub on pivot $p, the walk wants one to its right"; exit 4; }
    swipe 560 700 160 700 12 35
    shot t5-left hub none $((p + 1))
    swipe 160 700 560 700 12 35
    shot t5-right hub none "$p"
    while [ "$p" -lt 3 ]; do
        swipe 560 700 160 700 12 35
        p=$((p + 1))
        shot "t5-to-$p" hub none "$p"
    done
    while [ "$p" -gt 3 ]; do
        swipe 160 700 560 700 12 35
        p=$((p - 1))
        shot "t5-to-$p" hub none "$p"
    done
    swipe 360 1100 360 500 8 10
    shot fling hub none 3
    cancel 300 700
    shot f3-cancel hub none 3
    hold 360 700 900
    shot t12-open hub sheet
    swipe 14 700 434 700 12 35
    shot t12-close hub none 3
    tap 360 330
    shot t7-song nowplaying
    pcm_closed
    swipe 570 450 210 450 4 16
    shot t9 nowplaying
    tap 360 1160
    shot f4 nowplaying
    sleep 6
    shot f5 nowplaying
    tap 180 1034
    shot t11 queue
    swipe 14 700 434 700 12 35
    shot t11-back nowplaying
    swipe 360 8 360 300 4 20
    shot pulldown-open nowplaying pulldown
    swipe 360 300 360 8 4 20
    shot pulldown-close nowplaying
    if [ "$K" = 1 ]; then
        pcm_closed
        key 4 115
        pcm_closed
        key 4 115
        pcm_closed
        shot f10-up nowplaying volume - on 700
        sleep 3
        shot f10-gone nowplaying
    fi
    tap 78 73
    shot t8 hub
    swipe 14 700 434 700 12 35
    shot t4-home home
    tap 300 775
    shot t3-settings settings
    swipe 560 700 160 700 12 35
    shot t5-settings settings
    swipe 14 700 434 700 12 35
    shot t4-settings home
    if [ "$K" = 1 ]; then
        cable
        key 5 116 2300
        shot t13-open home dialog
        outside t13-open
        say "WALK_TAP t13 close at $ox $oy, outside the dialog rect"
        tap "$ox" "$oy"
        shot t13-close home
        cable
        key 5 116 80
        shot t19-off home none - off
        I0=$(irq)
        cable
        key 5 116 80
        sleep 2
        I0=$(irq)
        shot t19-on home
    fi
}

snap() {
    sp=$(pidof funeos)
    sg=$(pidof funeos-gl)
    grep -q " /sys/kernel/debug debugfs" /proc/mounts || { mount -t debugfs none /sys/kernel/debug && dm=1; }
    gc=$({ tr -s ' \t' ' ' < /sys/kernel/debug/gc/meminfo; } 2> /dev/null | grep -m1 Used | tr -d '\n')
    [ $dm = 1 ] && umount /sys/kernel/debug && dm=0
    pz=""
    [ -e "$D/gpu.pend" ] && pz=$(wc -c < "$D/gpu.pend")
    echo "SNAP $1 $(cut -d' ' -f1 /proc/uptime) p $sp h $sg pfd $(ls "/proc/$sp/fd" 2> /dev/null | wc -l) hfd $(ls "/proc/$sg/fd" 2> /dev/null | wc -l) statm [$(cut -d' ' -f2,3 "/proc/$sp/statm" 2> /dev/null)] anon $(grep RssAnon "/proc/$sp/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2) hrss $(grep VmRSS "/proc/$sg/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2) cma $(grep CmaFree /proc/meminfo | tr -s ' ' | cut -d' ' -f2) gc [$gc] pend [$(cat "$D/gpu.pend" 2> /dev/null)] pendsize $pz"
}

pan() {
    x0=$1 y0=$2 x1=$3 k=$4
    start_at "$x0" "$y0" "$5"
    i=1
    while [ $i -le "$k" ]; do
        if [ "$6" = x ]; then
            move_to $((x0 + (x1 - x0) * i / k))
        else
            move_to $((x0 + (x1 - x0) * i / k)) "$y0"
        fi
        i=$((i + 1))
    done
    send 14 14 "$7" "$GK"
}

kit() {
    q=front
    case $1 in
    swrfd14) pan 150 1000 600 15 7 xy "$1" ;;
    swlfd14)
        pan 600 1000 150 15 7 xy "$1"
        q=rest
        ;;
    swrh) pan 300 290 690 13 11 x "$1" ;;
    swrs) pan 300 775 690 13 12 x "$1" ;;
    esac
    shot "$1" home
    qp_is "$1" $q
}

g16() {
    wake
    shot start home
    snap start
    say "WALK_G16 plain"
    kit swrfd14
    kit swlfd14
    kit swrfd14
    kit swlfd14
    say "WALK_G16 probe a bluetooth cold"
    kit swrh
    kit swlfd14
    say "WALK_G16 probe b settings"
    kit swrs
    kit swlfd14
    say "WALK_G16 probe c settings again"
    kit swrs
    kit swlfd14
    snap end
    i=0
    while [ $i -lt 63 ]; do
        sleep 1
        guard
        i=$((i + 1))
    done
    snap quiet63
}

wok=0
case $W in
*..*) ;;
/data/local/tmp/?*) wok=1 ;;
esac
[ $wok = 1 ] || { say "WALK_STOP WALK_DIR $W is not under /data/local/tmp/"; echo WALKDONE; exit 2; }
if ! mkdir "$LK" 2> /dev/null; then
    lo=$(cat "$LK/owner" 2> /dev/null)
    lp=$(cat "$LK/pid" 2> /dev/null)
    if [ "$mode" != restore ] || [ "$lo" != "$O" ]; then
        say "WALK_LOCK_HELD $lo"
        echo WALKDONE
        exit 75
    fi
    case $lp in
    '' | *[!0-9]*)
        say "WALK_LOCK_HELD $O with no walk pid in $LK"
        echo WALKDONE
        exit 75
        ;;
    esac
    if walk_alive "$lp"; then
        say "WALK_LOCK_HELD $O: the walk $lp is alive and restores by itself"
        echo WALKDONE
        exit 75
    fi
    say "WALK_RESTORE takes over the lock its walk left, pid $lp is gone"
fi
echo $$ > "$LK/pid"
echo "$O" > "$LK/owner"
own=1
trap fin EXIT
trap 'exit 130' INT TERM HUP
umask 022
if [ "$mode" = restore ]; then
    say "WALK_RESTORE mode, save in $S: $(ls "$S" 2> /dev/null | tr '\n' ' ')"
    [ -e "$S/done" ] && saved=1
    I0=$(irq)
    tripped=1
    exit 0
fi
[ "$mode" = walk ] || { say "WALK_STOP mode $mode, want walk or restore"; exit 2; }
case $RT in
walk | g16) ;;
*) say "WALK_STOP WALK_ROUTE $RT, want walk or g16"; exit 2 ;;
esac
mkdir -p "$W"
free=$(df -k /data | tail -n 1 | tr -s ' ' | cut -d' ' -f4)
[ "${free:-0}" -gt 400000 ] || { say "WALK_STOP /data has ${free} kB free, want 400000"; exit 5; }
ts=${WALK_TOUCH:-$(evdev himax)}
ks=${WALK_KEYDEV:-$(evdev gpio-keys)}
ps=${WALK_POWERDEV:-$(evdev snvs-powerkey)}
[ -n "$ts" ] && [ -n "$ps" ] || { say "WALK_STOP input devices touch [$ts] power [$ps]"; exit 5; }
if [ "$K" = 1 ] && [ -z "$B" ]; then
    say "WALK_NOTE the key steps run only on a dev binary with noaudio and nullsink: no WALK_BIN, keys off"
    K=0
fi
[ "$K" = 1 ] && [ -z "$ks" ] && { say "WALK_STOP WALK_KEYS=1 and no keys device"; exit 5; }
[ -z "$B" ] || [ -f "$B" ] || { say "WALK_STOP WALK_BIN $B is not a file"; exit 5; }
[ -z "$B" ] || [ ! -e "$V/funeos" ] || { say "WALK_STOP WALK_BIN given and $V/funeos is already there"; exit 5; }
I0=$(irq)
[ -n "$I0" ] || { say "WALK_STOP no himax_tp line in /proc/interrupts"; exit 5; }
say "WALK_WATCH 60 s of the touch IRQ before any change"
quiet 60 || { say "WALK_STOP the touch IRQ moved in the 60 s watch, someone is on the unit"; exit 5; }
save || { say "WALK_STOP save failed"; exit 5; }
saved=1
rm -rf "${R:?}"
mkdir -p "$R"
say "WALK_GPU before: $(tr '\n' ';' < "$S/gpu.before")"
stop_player || { stopfail=1; say "WALK_STOP funeos still running after the stop"; exit 5; }
if [ ! -d "$V" ]; then
    mkdir "$V" && chmod 755 "$V"
fi
: > "$V/noaudio"
: > "$V/nullsink"
: > "$V/log"
[ "${WALK_STEP:-0}" = 1 ] && : > "$V/stepclock"
if [ -n "$B" ] && [ $(($(up_s) - stop_at)) -gt 30 ]; then
    say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop, no time for the install under the 35 s cap: image binary, keys off"
    K=0
    B=""
elif [ -n "$B" ]; then
    md5sum "$B" | cut -d' ' -f1 > "$S/madebin"
    feed
    cp "$B" "$V/funeos" && chown 0:0 "$V/funeos" && chmod 755 "$V/funeos" || {
        rm -f "${V:?}/funeos"
        say "WALK_STOP the copy of $B to $V/funeos failed"
        exit 5
    }
    feed
    if [ $(($(up_s) - stop_at)) -gt 30 ]; then
        rm -f "${V:?}/funeos"
        say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop after the copy, past 30 s: the copy is removed, image binary, keys off"
        K=0
        B=""
    fi
fi
if [ -e "$D/state.json" ]; then
    sed -i 's/"volume":[0-9]*/"volume":0/' "$D/state.json"
else
    state_default
fi
for kv in autoNowPlaying=on saverMode=off screenOffSeconds=0; do
    sed -i "/^${kv%%=*}=/d" "$D/settings.ini" 2> /dev/null
    echo "$kv" >> "$D/settings.ini"
done
start_player || { say "WALK_STOP funeos not up after the start"; exit 5; }
P=$(pidof funeos)
X=$(readlink "/proc/$P/exe")
if [ -n "$B" ]; then
    case $X in */dev/funeos) ;; *) say "WALK_STOP WALK_BIN installed but funeos runs $X"; exit 5 ;; esac
fi
L=$(wc -c < "$G" 2> /dev/null || echo 0)
quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the start, someone is on the unit"; exit 3; }
I0=$(irq)
say "WALK_BEGIN player $P exe $X helper $(pidof funeos-gl) touch $ts keys ${ks:-none} power $ps irq $I0 keys $K step ${WALK_STEP:-0} route $RT"
E=""
rec 3 47 0
rec 3 57 -1
rec 1 330 0
rec 0 0 0
GU=$E
E=""
rec 3 57 -1
rec 1 330 0
rec 0 0 0
GK=$E
exec 3> "/dev/input/$ts" 5> "/dev/input/$ps"
[ "$K" = 1 ] && exec 4> "/dev/input/$ks"
fds=1
if [ "$RT" = g16 ]; then
    g16
else
    walk
fi
say "WALK_END $n steps"
