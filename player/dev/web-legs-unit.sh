#!/bin/sh
umask 077
W=$(cd "$(dirname "$0")" && pwd)
chmod 700 "$W" || exit 1
ME=$W/web-legs-unit.sh
S=$W/save
FOLLOW=$W/follow.log
FOLLOW_AWK='
BEGIN {
    pend = 1
    n = 0
    up = 0
    if ((getline s < st) > 0) {
        split(s, a, " ")
        pend = a[1] + 0
        n = a[2] + 0
        up = a[3] + 0
    }
    close(st)
}
function flush() {
    if (hold != "")
        print hold
    hold = ""
}
function count(why) {
    print "follow: " n " append lines not copied" why
    n = 0
    up = 0
}
function take(l) {
    if (l ~ /^funeos: web append [0-9]+ at [0-9]+ queued, audible -?[0-9]+$/ || l ~ /^funeos: web append .* at [0-9]+, [0-9]+ bytes$/) {
        up = 1
        if (pend) {
            pend = 0
            print l
        } else if (l ~ / bytes$/) {
            if (hold != "")
                n++
            hold = l
        } else {
            n++
        }
        return
    }
    flush()
    pend = 1
    if (l ~ /^funeos: web upload .* ended: /)
        count("")
    else if (l ~ /^funeos: start / && up)
        count(", the upload had no end line before this player start")
    print l
}
NR > 1 { take(prev) }
{ prev = $0 }
END {
    if (NR > 0) {
        if (part)
            printf "%s", prev > carry
        else
            take(prev)
    }
    flush()
    print pend, n, up > st
}'
D=${WEBLEG_DATA:?}/funeos
V=$D/dev
M=${WEBLEG_MOUNT:?}
J=$M/funeos/devtest/webui
B=${WEBLEG_BOARD:?}
NOBT=${WEBLEG_NOBT:?}
O=${WEBLEG_OWNER:?}
MADE=${WEBLEG_MADE:-0}
ID=${WEBLEG_WEBID:?}
PCMJACK=${WEBLEG_PCMJACK:?}
lock=${WEBLEG_LOCK:-/tmp/funeos-devlock}
T=${WEBLEG_RUN:-/tmp/funeos}
FSH=${WEBLEG_FUNEOS_SH:-/usr/bin/funeos.sh}
TAINT=${WEBLEG_TAINT:-/proc/sys/kernel/tainted}
MARK_S=${WEBLEG_MARK_S:-120}
START_S=${WEBLEG_START_S:-30}
SAVED="settings.ini state.json playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc runs crash.seen crash.log crash.log.1"
[ "$B" = a105 ] && SAVED="$SAVED gpufail gpu.hang gpu.pend"
FLAGS="log noaudio nullsink noscrob webparts"
BEAT_S=${WEBLEG_BEAT_S:-300}

say() {
    echo "$*"
}

fail() {
    say "WEBLEG_FAIL $1 $2"
    return 1
}

files() {
    for f in $SAVED; do
        echo "$f"
    done
    for c in "$D"/cards/*/; do
        [ -d "$c" ] || continue
        c=${c#"$D"/cards/}
        c=${c%/}
        for f in queue.bin history.bin spot.json pins.bin books.bin seekidx.bin playlists.bin lyroff.bin; do
            echo "cards/$c/$f"
        done
    done
}

alive() {
    case $1 in '' | *[!0-9]*) return 1 ;; esac
    kill -0 "$1" 2> /dev/null
}

bootid() {
    cat /proc/sys/kernel/random/boot_id 2> /dev/null
}

busy_take() {
    i=0
    while ! mkdir "$W/busy" 2> /dev/null; do
        bp=$(cat "$W/busy/pid" 2> /dev/null)
        bb=$(cat "$W/busy/boot" 2> /dev/null)
        if { ! alive "$bp" || [ "$bb" != "$(bootid)" ]; } && [ $i -ge 2 ]; then
            if mv "$W/busy" "$W/busy.$$" 2> /dev/null; then
                say "WEBLEG_BUSY $W/busy left by pid ${bp:-none}, taken over for $1"
                rm -rf "${W:?}/busy.$$"
            fi
            continue
        fi
        [ $i -lt 600 ] || { say "WEBLEG_STOP $W/busy held by pid $bp for 600 s"; return 1; }
        sleep 1
        i=$((i + 1))
    done
    echo $$ > "$W/busy/pid" && bootid > "$W/busy/boot" && echo "$1" > "$W/busy/verb"
}

busy_drop() {
    [ "$(cat "$W/busy/pid" 2> /dev/null)" = $$ ] && rm -rf "${W:?}/busy"
    return 0
}

beat() {
    read -r u x < /proc/uptime
    echo "${u%%.*}" > "$W/beat.$$" && mv "$W/beat.$$" "$W/beat"
}

bt_seen() {
    bv=$(sed -n "s/^$1=//p" "$D/settings.ini" 2> /dev/null | tail -n 1 | tr a-f A-F)
    for bm in $NOBT; do
        bm=$(echo "$bm" | tr a-f A-F)
        case $bv in *"$bm"*)
            echo match
            return 0
            ;;
        esac
    done
    echo "no match"
}

companion_on() {
    [ "$(sed -n 's/^companion=//p' "$D/settings.ini" 2> /dev/null | tail -n 1)" != off ]
}

bt_run() {
    bl=$(bt_seen btLastPhone)
    bc=$(bt_seen companionPhone)
    companion_on && co=on || co=off
    say "WEBLEG_BT companion $co, companionPhone $bc, btLastPhone $bl"
    [ "$bl" = "no match" ] || { say "WEBLEG_STOP btLastPhone is a WEB_LEGS_NOBT phone: set it to the run's peer with funeOS stopped first"; return 5; }
}

bt_safe() {
    bt_run || return 5
    [ $co = off ] || [ "$bc" = "no match" ] || { say "WEBLEG_STOP companion is on with a WEB_LEGS_NOBT companionPhone, no start"; return 5; }
}

stop_player() {
    read -r sp0 x < /proc/uptime
    "$FSH" stop > /dev/null 2>&1
    while pidof funeos > /dev/null || alive "$(cat "$T/funeos.launcher.lock/pid" 2> /dev/null)"; do
        read -r sp1 x < /proc/uptime
        [ $((${sp1%%.*} - ${sp0%%.*})) -lt 120 ] || return 1
        sleep 1
    done
}

start_player() {
    bt_safe || return 5
    "$FSH" restart > /dev/null 2>&1
    i=0
    while ! pidof funeos > /dev/null && [ $i -lt 30 ]; do
        sleep 1
        i=$((i + 1))
    done
    pidof funeos > /dev/null
}

setkey() {
    sed -i "/^${1%%=*}=/d" "$D/settings.ini" && echo "$1" >> "$D/settings.ini"
}

state_default() {
    printf '{"index":0,"position":0,"shuffle":false,"repeat":"off","status":"paused","queueRev":0,"volume":0}\n' > "$1"
}

volume0() {
    if [ ! -e "$1" ] || grep -q '^[[:space:]]*{[[:space:]]*}[[:space:]]*$' "$1"; then
        state_default "$1"
    elif grep -q '"volume":' "$1"; then
        sed -i 's/"volume":[[:space:]]*[0-9]*/"volume":0/' "$1"
    else
        sed -i '1s/^[[:space:]]*{/{"volume":0,/' "$1"
    fi
    grep -qE '"volume":0([^0-9]|$)' "$1"
}

scrob_md5() {
    if [ -f "$M/.scrobbler.log" ]; then
        md5sum "$M/.scrobbler.log" | cut -d' ' -f1
    else
        echo absent
    fi
}

wifi_state() {
    echo "wlan0 $(cat /sys/class/net/wlan0/operstate 2> /dev/null || echo absent), $(ip -4 addr show wlan0 2> /dev/null | grep -c 'inet ') ipv4"
}

bytes() {
    [ -f "$1" ] && wc -c < "$1" || echo 0
}

kib() {
    du -sk "$1" 2> /dev/null | cut -f1
}

room() {
    push=$(($2 + 16))
    [ "$3" = 1 ] || push=$((push + $1))
    need=0
    for c in "$D"/cards/*/; do
        [ -d "$c" ] || continue
        n=0
        for f in library.bin paths.bin queue.bin seekidx.bin books.bin; do
            n=$((n + $(bytes "$c$f")))
        done
        n=$(((n + 2097152 + 1023) / 1024))
        [ $n -gt $need ] && need=$n
    done
    [ $need -lt 4096 ] && need=4096
    sv=0
    while read -r f; do
        [ -e "$D/$f" ] && sv=$((sv + $(kib "$D/$f")))
    done < "$W/plan.set"
    for f in "$D/web" "$V/funeos" "$V/funeos-web" "$V/funeos-gl" "$V/webroot" "$V/web"; do
        [ -e "$f" ] && sv=$((sv + $(kib "$f")))
    done
    free=$(df -Pk "$WEBLEG_DATA" | awk 'NR == 2 {print $4}')
    want=$((need + sv + push + 1024))
    say "WEBLEG_ROOM free $free KiB, card need $need, save $sv, pushed beside the dev binary $push, 1024 spare, dev binary $1 counted $([ "$3" = 1 ] && echo free || echo used): want $want"
    [ "${free:-0}" -ge $want ]
}

wpa_level() {
    c=$(sed -n 's/^ctrl_interface=//p' "$D/wifi/wpa_supplicant.conf" 2> /dev/null | tail -n 1)
    c=${c#DIR=}
    c=${c%% *}
    [ -n "$c" ] || { say "WEBLEG_WIFI no ctrl_interface line in $D/wifi/wpa_supplicant.conf"; return 1; }
    w=$(command -v wpa_cli || echo /usr/sbin/wpa_cli)
    [ -x "$w" ] || { say "WEBLEG_WIFI no wpa_cli"; return 1; }
    i=0
    while [ ! -S "$c/wlan0" ] && [ $i -lt "${2:-0}" ]; do
        sleep 1
        i=$((i + 1))
    done
    [ -S "$c/wlan0" ] || { say "WEBLEG_WIFI no socket $c/wlan0 after $i s"; return 1; }
    say "WEBLEG_WIFI log_level $1 after $i s: $("$w" -p "$c" -i wlan0 log_level "$1" 2>&1 | tr '\n' ' ')"
    if [ "$1" = DEBUG ]; then
        true > "$W/wifidebug"
    else
        rm -f "$W/wifidebug"
    fi
}

cardprep() {
    [ -e "$S/done" ] || { say "WEBLEG_STOP nothing saved"; return 1; }
    ! pidof funeos > /dev/null || { say "WEBLEG_STOP funeos runs, the card prep needs it stopped"; return 1; }
    [ ! -e "$J" ] || { say "WEBLEG_STOP $J is there from an earlier run"; return 3; }
    [ ! -e "$M/webleg-canary" ] || { say "WEBLEG_STOP $M/webleg-canary is there from an earlier run"; return 3; }
    true > "$S/jail.made" && true > "$S/jail" || { fail write "$S/jail"; return 1; }
    for d in "$M/funeos" "$M/funeos/devtest" "$J"; do
        [ -d "$d" ] && continue
        echo "$d" >> "$S/jail.made" && mkdir "$d" || { fail mkdir "$d"; return 1; }
    done
    mkdir -p "$J/locks/.hidden" "$J/locks/Long Name Folder" "$J/up" || { fail mkdir "$J/locks"; return 1; }
    true > "$V/webparts" || { fail write "$V/webparts"; return 1; }
    if [ "$PCMJACK" = 1 ]; then
        true > "$V/noaudio" || { fail write "$V/noaudio"; return 1; }
        true > "$V/nullsink" || { fail write "$V/nullsink"; return 1; }
    fi
    pl=
    for d in "$M"/*/; do
        n=${d%/}
        n=${n##*/}
        [ "$(echo "$n" | tr A-Z a-z)" = playlists ] && pl=$M/$n
    done
    if [ -z "$pl" ]; then
        pl=$M/Playlists
        echo "$pl" > "$S/lists.made" && mkdir "$pl" || { fail mkdir "$pl"; return 1; }
    fi
    echo "$pl" > "$S/lists.dir" || { fail write "$S/lists.dir"; return 1; }
    mkdir "$S/lists" || { fail mkdir "$S/lists"; return 1; }
    (cd "$pl" && for f in *; do [ ! -f "$f" ] || { cp -p "$f" "$S/lists/" && md5sum "$f"; } || exit 1; done) > "$S/lists.md5" ||
        { fail copy "$pl"; return 1; }
    say "WEBLEG_CARDPREP $J made, $V/webparts set$([ "$PCMJACK" = 1 ] && echo ", noaudio and nullsink set (the $B PCM needs the jack)"), $(wc -l < "$S/lists.md5") playlists in $pl kept by md5, $(grep ' '"$M"' ' /proc/mounts | cut -d' ' -f3,4), free $(df -Pk "$M" | awk 'NR == 2 {print $4}') KiB"
}

cardlists() {
    pl=$(cat "$S/lists.dir") || { fail read "$S/lists.dir"; return 1; }
    for x in a b; do
        f=$pl/webleg-$x.m3u8
        [ ! -e "$f" ] || { say "WEBLEG_STOP $f is there"; return 1; }
        echo "$f" >> "$S/lists.ours" || { fail write "$S/lists.ours"; return 1; }
        { echo '#EXTM3U'; for t in "$J"/lib200/*.flac; do echo "../funeos/devtest/webui/lib200/${t##*/}"; done; } > "$f" ||
            { fail write "$f"; return 1; }
    done
    say "WEBLEG_LISTS $(grep -c lib200/ "$pl/webleg-a.m3u8") tracks in each of $pl/webleg-a.m3u8 and webleg-b.m3u8"
}

partsflag() {
    [ -e "$S/done" ] || { say "WEBLEG_STOP nothing saved"; return 1; }
    true > "$V/webparts" || { fail write "$V/webparts"; return 1; }
    say "WEBLEG_PARTS $V/webparts set with no test folder on the card: every web card write fails"
}

sample_stop() {
    [ -e "$W/sample.pid" ] || return 0
    read -r sp sb < "$W/sample.pid" || sp=
    if alive "$sp" && [ "$sb" = "$(bootid)" ] && tr '\0' ' ' < "/proc/$sp/cmdline" 2> /dev/null | grep -q 'web-legs-unit.sh sample '; then
        kill "$sp" 2> /dev/null
    fi
    rm -f "$W/sample.pid"
    return 0
}

gone_n() {
    gd=$1
    set -- "$gd"/*
    [ "$#$1" != "1$gd/*" ] || [ -e "$1" ] || set --
    g=$#
    set -- "$gd"/*/*
    [ "$#$1" != "1$gd/*/*" ] || [ -e "$1" ] || set --
    g=$((g + $#))
}

sample() {
    out=$W/$1 period=$2 pid=$3 gone=${4:-}
    sample_stop
    echo "$$ $(bootid)" > "$W/sample.pid"
    rm -f "$W/sample.stop" "$out"
    d=$(awk -v p="$period" 'BEGIN { printf "%.3f", p / 1000 }')
    sleep "$d" 2> /dev/null || d=1
    rs=$(sed -n 's/^VmRSS: *\([0-9]*\).*/\1/p' "/proc/$pid/status")
    read -r sz res x < "/proc/$pid/statm"
    pg=4
    [ -z "$rs" ] || [ "${res:-0}" -le 0 ] || pg=$(((rs + res / 2) / res))
    echo "# uptime anon_kib memavail_kib gone_entries count_end_uptime, period $d s, anon (statm resident less shared) x $pg KiB pages, gone_entries the entries of the gone dir and of its folders by a glob with no stat" > "$out"
    i=0
    while [ ! -e "$W/sample.stop" ] && [ -d "$W" ] && alive "$pid" && [ $i -lt 20000 ]; do
        read -r u x < /proc/uptime
        g=- u1=-
        if [ -n "$gone" ]; then
            gone_n "$gone"
            read -r u1 x < /proc/uptime
        fi
        rs=0 sh=0
        read -r sz rs sh x < "/proc/$pid/statm" 2> /dev/null
        av=$(sed -n 's/^MemAvailable: *\([0-9]*\).*/\1/p' /proc/meminfo)
        echo "$u $(((rs - sh) * pg)) ${av:-0} $g $u1" >> "$out"
        sleep "$d"
        i=$((i + 1))
    done
    [ "$(cut -d' ' -f1 "$W/sample.pid" 2> /dev/null)" != $$ ] || rm -f "$W/sample.pid"
}

follow_id() {
    set -- $(ls -iLn "/proc/self/fd/$1" 2> /dev/null)
    echo "${1:--} ${6:-0}"
}

follow_alive() {
    [ -e "$W/follow.pid" ] || { fp=; return 1; }
    read -r fp fb < "$W/follow.pid" || { fp=; return 1; }
    alive "$fp" && [ "$fb" = "$(bootid)" ] && tr '\0' ' ' < "/proc/$fp/cmdline" 2> /dev/null | grep -q 'web-legs-unit.sh followloop'
}

follow_lock() {
    k=0
    while ! mkdir "$W/follow.lock" 2> /dev/null; do
        k=$((k + 1))
        [ $k -lt 100 ] || return 1
        lp=$(cat "$W/follow.lock/pid" 2> /dev/null)
        if [ -n "$lp" ] && ! alive "$lp"; then
            follow_unlock
            continue
        fi
        sleep 0.1
    done
    echo $$ > "$W/follow.lock/pid"
}

follow_unlock() {
    rm -f "${W:?}/follow.lock/pid"
    rmdir "$W/follow.lock" 2> /dev/null
    return 0
}

follow_room() {
    [ ! -e "$W/follow.full" ] || return 1
    floor=$(($(cat "$W/need" 2> /dev/null || echo 0) + 1024))
    free=$(df -Pk "$WEBLEG_DATA" | awk 'NR == 2 {print $4}')
    [ "${free:-0}" -lt $floor ] || return 0
    echo "$WEBLEG_DATA has ${free:-?} KiB free, under the card need and 1024 KiB spare ($floor KiB), at follow line $(wc -l < "$FOLLOW")" > "$W/follow.full"
    return 1
}

follow_copy() {
    [ "$3" -gt "$2" ] || [ "$4" = last ] || return 0
    {
        [ ! -f "$W/follow.carry" ] || cat "$W/follow.carry"
        [ "$3" -le "$2" ] || tail -c +$(($2 + 1)) "/proc/self/fd/$1" | head -c $(($3 - $2))
    } > "$W/follow.chunk" || return 1
    rm -f "${W:?}/follow.carry"
    [ -s "$W/follow.chunk" ] || return 0
    part=0
    [ "$4" = last ] || [ "$(tail -c 1 "$W/follow.chunk" | wc -l)" -gt 0 ] || part=1
    awk -v part=$part -v carry="$W/follow.carry" -v st="$W/follow.app" "$FOLLOW_AWK" "$W/follow.chunk" >> "$FOLLOW"
}

follow_pass() {
    read -r si so < "$W/follow.state" || return 1
    k=0
    until { command exec 4< "$T/funeos.log"; } 2> /dev/null; do
        [ "$si" != - ] || return 0
        if { command exec 5< "$T/funeos.log.1"; } 2> /dev/null; then
            id=$(follow_id 5)
            if [ "${id% *}" = "$si" ]; then
                follow_copy 5 "$so" "${id#* }" last || { exec 5<&-; return 1; }
                exec 5<&-
                echo "$(wc -l < "$FOLLOW") $si -" >> "$W/follow.rot"
                echo "- 0" > "$W/follow.state"
                return 0
            fi
            exec 5<&-
        fi
        k=$((k + 1))
        [ $k -lt 20 ] || return 4
        sleep 0.05
    done
    id=$(follow_id 4)
    ni=${id% *} sz=${id#* }
    [ "$ni" != - ] || { exec 4<&-; return 1; }
    if [ "$ni" != "$si" ]; then
        if [ "$si" != - ]; then
            oi=-
            if { command exec 5< "$T/funeos.log.1"; } 2> /dev/null; then
                id=$(follow_id 5)
                oi=${id% *}
            fi
            if [ "$oi" = "$si" ]; then
                follow_copy 5 "$so" "${id#* }" last || { exec 4<&- 5<&-; return 1; }
                echo "$(wc -l < "$FOLLOW") $si $ni" >> "$W/follow.rot"
            else
                echo "funeos.log went from inode $si to $ni while funeos.log.1 is inode $oi, so the lines of a file between them are lost, at follow line $(wc -l < "$FOLLOW")" >> "$W/follow.gap"
            fi
            exec 5<&-
        fi
        so=0
        echo "$ni 0" > "$W/follow.state"
    elif [ "$sz" -lt "$so" ]; then
        echo "funeos.log inode $ni shrank from $so to $sz bytes, at follow line $(wc -l < "$FOLLOW")" >> "$W/follow.gap"
        so=0
    fi
    follow_copy 4 "$so" "$sz" || { exec 4<&-; return 1; }
    exec 4<&-
    echo "$ni $sz" > "$W/follow.state"
}

followloop() {
    echo "$$ $(bootid)" > "$W/follow.pid"
    i=0
    while [ ! -e "$W/follow.stop" ] && [ -d "$S" ]; do
        if follow_lock; then
            perr=$(follow_pass 2>&1)
            prc=$?
            follow_unlock
            [ $prc = 0 ] || [ $prc = 4 ] || echo "pass rc $prc at follow line $(wc -l < "$FOLLOW"): $(printf '%s\n' "$perr" | tail -n 1)" >> "$W/follow.err"
        fi
        i=$((i + 1))
        [ $((i % 10)) != 0 ] || follow_room || break
        sleep 1
    done
}

follow() {
    case $1 in end | all) ;; *) say "WEBLEG_FOLLOW follow takes end or all, not '$1'"; return 2 ;; esac
    [ -e "$S/done" ] || { say "WEBLEG_STOP nothing saved"; return 1; }
    if follow_alive; then
        say "WEBLEG_FOLLOW pid $fp follows already"
        return 1
    fi
    rm -f "${W:?}/follow.pid" "$W/follow.stop" "$W/follow.app" "$W/follow.carry" "$W/follow.chunk"
    follow_unlock
    [ -e "$FOLLOW" ] || true > "$FOLLOW" || { fail write "$FOLLOW"; return 1; }
    st="- 0"
    if [ "$1" = end ] && { command exec 4< "$T/funeos.log"; } 2> /dev/null; then
        st=$(follow_id 4)
        exec 4<&-
    fi
    echo "$st" > "$W/follow.state" || { fail write "$W/follow.state"; return 1; }
    at=$(wc -l < "$FOLLOW")
    nohup setsid sh "$ME" followloop > "$W/follow.out" 2>&1 < /dev/null &
    i=0
    fp=
    while [ $i -lt 50 ]; do
        { read -r fp fb < "$W/follow.pid"; } 2> /dev/null && break
        fp=
        sleep 0.1
        i=$((i + 1))
    done
    alive "$fp" || { say "WEBLEG_FOLLOW no follower pid in $W/follow.pid 5 s after its start"; return 1; }
    say "WEBLEG_FOLLOW pid $fp follows $T/funeos.log into $FOLLOW from line $at, $([ "$1" = end ] && echo "at the log's end (inode ${st% *} at ${st#* } bytes)" || echo "from the log's start")"
}

followed() {
    follow_room || { say "WEBLEG_FOLLOW stopped copying: $(cat "$W/follow.full")"; return 3; }
    follow_alive || { say "WEBLEG_FOLLOW no follower runs: pid ${fp:-none} in $W/follow.pid"; return 3; }
    [ ! -s "$W/follow.err" ] || { say "WEBLEG_FOLLOW the follower's pass failed: $(tail -n 1 "$W/follow.err")"; return 3; }
    follow_lock || { say "WEBLEG_FOLLOW $W/follow.lock held by pid $(cat "$W/follow.lock/pid" 2> /dev/null) for 10 s"; return 3; }
    perr=$(follow_pass 2>&1)
    prc=$?
    follow_unlock
    [ $prc = 0 ] || { say "WEBLEG_FOLLOW the pass over $T/funeos.log failed rc $prc$([ $prc = 4 ] && echo ", funeos.log absent for 1 s"): $(printf '%s\n' "$perr" | tail -n 1)"; return 3; }
    [ ! -e "$W/follow.gap" ] || { say "WEBLEG_FOLLOW lost lines: $(tail -n 1 "$W/follow.gap")"; return 3; }
    case $1 in
        count) wc -l < "$FOLLOW" ;;
        rots) if [ -f "$W/follow.rot" ]; then wc -l < "$W/follow.rot"; else echo 0; fi ;;
        '' | *[!0-9]*) say "WEBLEG_FOLLOW no line count '$1'"; return 2 ;;
        *) tail -n +$(($1 + 1)) "$FOLLOW" ;;
    esac
}

follow_stop() {
    [ -e "$W/follow.pid" ] || return 0
    true > "$W/follow.stop"
    if follow_alive; then
        kill "$fp" 2> /dev/null
        i=0
        while alive "$fp" && [ $i -lt 10 ]; do
            sleep 0.5
            i=$((i + 1))
        done
        ! alive "$fp" || { say "WEBLEG_FOLLOW pid $fp still runs 5 s after its TERM"; return 1; }
    fi
    rm -f "${W:?}/follow.pid" "$W/follow.state" "$W/follow.app" "$W/follow.carry" "$W/follow.chunk"
    follow_unlock
}

deadman_start() {
    beat || return 1
    rm -f "$W/deadman.stop"
    nohup setsid sh "$ME" deadman >> "$W/deadman.log" 2>&1 < /dev/null &
    echo $! > "$W/deadman.pid"
}

save() {
    [ ! -e "$S" ] || { say "WEBLEG_STOP $S is there from an earlier run: restore it first"; return 3; }
    rm -f "$W/proven"
    bt_run || return 5
    [ "$(bt_seen companionPhone)" = match ] && cm=1 || cm=0
    files > "$W/plan.set"
    room "$1" "$2" "$3" || { say "WEBLEG_STOP not enough room on $WEBLEG_DATA for the save and the push"; return 4; }
    echo "$need" > "$W/need" || { fail write "$W/need"; return 1; }
    mkdir -m 700 "$S" || { fail mkdir "$S"; return 1; }
    read -r u x < /proc/uptime
    echo "$(bootid) ${u%%.*} $(cat "$TAINT" 2> /dev/null || echo 0)" > "$S/run0" || { fail write "$S/run0"; return 1; }
    mv "$W/plan.set" "$S/set" || { fail mv "$S/set"; return 1; }
    deadman_start || { fail write "$W/beat"; return 1; }
    if pidof funeos > /dev/null; then
        true > "$S/running" || { fail write "$S/running"; return 1; }
    fi
    [ -d "$V" ] || { mkdir "$V" && true > "$S/nodev"; } || { fail mkdir "$V"; return 1; }
    true > "$S/flags" || { fail write "$S/flags"; return 1; }
    for x in $FLAGS; do
        [ -e "$V/$x" ] && echo "$x" >> "$S/flags"
    done
    wifi_state > "$S/wifi.before"
    if ! grep -qx noscrob "$S/flags"; then
        true > "$V/noscrob" || { fail write "$V/noscrob"; return 1; }
        pidof funeos > /dev/null && kill -HUP $(pidof funeos)
    fi
    stop_player || { say "WEBLEG_STOP funeos did not stop"; return 1; }
    bt_run || return 5
    [ "$(bt_seen companionPhone)" = match ] && cm=1
    if [ $cm = 1 ]; then
        true > "$S/match" || { fail write "$S/match"; return 1; }
    fi
    true > "$S/absent" || { fail write "$S/absent"; return 1; }
    mkdir "$S/f" || { fail mkdir "$S/f"; return 1; }
    while read -r f; do
        if [ -e "$D/$f" ]; then
            case $f in */*) mkdir -p "$S/f/${f%/*}" || { fail mkdir "$S/f/${f%/*}"; return 1; } ;; esac
            cp -p "$D/$f" "$S/f/$f" || { fail cp "$D/$f"; return 1; }
        else
            echo "$f" >> "$S/absent" || { fail write "$S/absent"; return 1; }
        fi
    done < "$S/set"
    [ ! -e "$S/f/state.json" ] || volume0 "$S/f/state.json" || { fail volume0 "$S/f/state.json"; return 1; }
    if [ -e "$D/web" ]; then
        cp -a "$D/web" "$S/web" || { fail cp "$D/web"; return 1; }
    else
        true > "$S/web.absent" || { fail write "$S/web.absent"; return 1; }
    fi
    for x in funeos funeos-web web $([ "$B" = a105 ] && echo funeos-gl); do
        [ ! -e "$V/$x" ] || cp -p "$V/$x" "$S/dev.$x" || { fail cp "$V/$x"; return 1; }
    done
    [ ! -e "$V/webroot" ] || cp -a "$V/webroot" "$S/dev.webroot" || { fail cp "$V/webroot"; return 1; }
    scrob_md5 > "$S/scrob.md5" || { fail write "$S/scrob.md5"; return 1; }
    (cd "$S/f" && find . -type f | sort | while read -r f; do md5sum "$f" || exit 1; done) > "$S/md5" ||
        { fail md5 "$S/f"; return 1; }
    echo ok > "$S/done" || { fail write "$S/done"; return 1; }
    for kv in saverMode=off screenOffSeconds=0 scrobble=off powerOnVolume=0 powerOnScale=0; do
        setkey "$kv" || { fail setkey "$kv"; return 1; }
    done
    if [ "$B" = r1 ] || [ $cm = 1 ]; then
        setkey companion=off || { fail setkey companion=off; return 1; }
        say "WEBLEG_COMPANION off for the run ($([ $cm = 1 ] && echo "a WEB_LEGS_NOBT companionPhone" || echo "the R1"))"
    fi
    while read -r f; do
        case $f in cards/*/queue.bin | cards/*/spot.json) rm -f "${D:?}/$f" ;; esac
    done < "$S/set"
    if [ -e "$S/f/state.json" ]; then
        cp -p "$S/f/state.json" "$D/state.json" || { fail cp "$D/state.json"; return 1; }
    else
        state_default "$D/state.json" || { fail write "$D/state.json"; return 1; }
    fi
    rm -f "${V:?}/web"
    true > "$V/log" || { fail write "$V/log"; return 1; }
    say "WEBLEG_SAVED $(wc -l < "$S/set") files, $(wc -l < "$S/absent") absent, web $([ -e "$S/web.absent" ] && echo absent || echo kept), $(cat "$S/wifi.before"), scrobbler.log $(cat "$S/scrob.md5")"
}

start() {
    [ -e "$S/done" ] || { say "WEBLEG_STOP nothing saved"; return 1; }
    [ -f "$V/funeos.tmp" ] && [ -f "$V/funeos-web.tmp" ] || { say "WEBLEG_STOP no $V/funeos.tmp or $V/funeos-web.tmp"; return 1; }
    md5sum "$V/funeos.tmp" | cut -d' ' -f1 > "$S/made.md5" || { fail md5 "$V/funeos.tmp"; return 1; }
    if [ "$B" = a105 ]; then
        [ -f "$V/funeos-gl.tmp" ] || { say "WEBLEG_STOP no $V/funeos-gl.tmp"; return 1; }
        glg=$(sed -n 's/^gl:[^:]*:\([0-9][0-9]*\):.*/\1/p' /etc/group 2> /dev/null)
        [ -n "$glg" ] || { fail gid "/etc/group gl"; return 1; }
        md5sum "$V/funeos-gl.tmp" | cut -d' ' -f1 > "$S/made.gl.md5" || { fail md5 "$V/funeos-gl.tmp"; return 1; }
    fi
    stop_player || { say "WEBLEG_STOP funeos did not stop"; return 1; }
    chown 0:0 "$V/funeos.tmp" && chmod 755 "$V/funeos.tmp" && mv "$V/funeos.tmp" "$V/funeos" ||
        { fail install "$V/funeos"; return 1; }
    chown "0:$ID" "$V/funeos-web.tmp" && chmod 750 "$V/funeos-web.tmp" && mv "$V/funeos-web.tmp" "$V/funeos-web" ||
        { fail install "$V/funeos-web"; return 1; }
    if [ "$B" = a105 ]; then
        chown "0:$glg" "$V/funeos-gl.tmp" && chmod 750 "$V/funeos-gl.tmp" && mv "$V/funeos-gl.tmp" "$V/funeos-gl" ||
            { fail install "$V/funeos-gl"; return 1; }
        say "WEBLEG_GL $V/funeos-gl 0:$glg 750 md5 $(cat "$S/made.gl.md5")"
    fi
    rm -rf "${V:?}/webroot"
    mkdir -m 750 "$V/webroot" && mkdir -m 750 "$V/webroot/web" && true > "$V/webroot/web/manifest" &&
        chmod 640 "$V/webroot/web/manifest" && chown -R "0:$ID" "$V/webroot" || { fail install "$V/webroot"; return 1; }
    start_player || { say "WEBLEG_STOP funeos did not start"; return 1; }
    sleep 2
    p=$(pidof funeos)
    e=$(readlink "/proc/$p/exe")
    case $e in
        "$V/funeos" | "$(readlink -f "$V/funeos")") say "WEBLEG_STARTED pid $p exe $e" ;;
        *) say "WEBLEG_STOP funeos $p runs $e, not $V/funeos"; return 1 ;;
    esac
}

imagever() {
    cat "$T/funeos.log.1" "$T/funeos.log" 2> /dev/null | awk '
        $2 ~ /^funeos\.sh\[[0-9]+\]:$/ && $3 == "start" { img = $5 ~ /\/usr\/bin\/funeos$/; next }
        $1 == "funeos:" && $2 == "start" && img { v = $3; sub(/,$/, "", v); last = v }
        END { print last }'
}

uids() {
    for s in /proc/[0-9]*/status; do
        n= u=
        st=$(cat "$s" 2> /dev/null) || continue
        while read -r k v x; do
            case $k in
                Name:) n=$v ;;
                Uid:) u=$v; break ;;
            esac
        done << EOF
$st
EOF
        [ "$u" = "$ID" ] || continue
        p=${s#/proc/}
        echo "${p%/status} $n"
    done
    return 0
}

reap() {
    ps1=$(uids)
    [ -n "$ps1" ] || return 0
    say "WEBLEG_REAP TERM uid $ID: $(echo "$ps1" | tr '\n' ';')"
    echo "$ps1" | while read -r p n; do kill -TERM "$p" 2> /dev/null; done
    sleep 2
    ps1=$(uids)
    if [ -n "$ps1" ]; then
        say "WEBLEG_REAP KILL uid $ID: $(echo "$ps1" | tr '\n' ';')"
        echo "$ps1" | while read -r p n; do kill -KILL "$p" 2> /dev/null; done
        sleep 1
    fi
    ps1=$(uids)
    [ -z "$ps1" ] || { say "WEBLEG_REAP left: $(echo "$ps1" | tr '\n' ';')"; return 1; }
}

start_found() {
    "$FSH" restart > /dev/null 2>&1
    i=0
    while ! pidof funeos > /dev/null && [ $i -lt "$START_S" ]; do
        sleep 1
        i=$((i + 1))
    done
    pidof funeos > /dev/null
}

marks() {
    i=0
    while [ $i -lt "$MARK_S" ]; do
        p=$(pidof funeos)
        mode=$(cat "$T/funeos.mode" 2> /dev/null)
        [ -n "$p" ] && [ -e "$T/funeos.home" ] && { [ "$B" != a105 ] || [ "$mode" = normal ]; } && break
        sleep 1
        i=$((i + 1))
    done
    if [ $i -ge "$MARK_S" ]; then
        say "WEBLEG_HOLD no start marks $MARK_S s after the start: pid ${p:-none}, $T/funeos.home $([ -e "$T/funeos.home" ] && echo there || echo absent)$([ "$B" = a105 ] && echo ", funeos.mode ${mode:-absent}")"
        return 1
    fi
    read -r b0 u0 t0 x < "$S/run0" 2> /dev/null || b0=
    tn=$(cat "$TAINT" 2> /dev/null)
    case $tn in '' | *[!0-9]*) tn=0 ;; esac
    case $t0 in '' | *[!0-9]*) t0=0 ;; esac
    [ "$b0" = "$(bootid)" ] || u0=0
    oops=$(dmesg 2> /dev/null | awk -v u="${u0:-0}" '/Oops/ { t = $0; sub(/^\[ */, "", t); sub(/\].*/, "", t); if (t + 0 >= u) n++ } END { print n + 0 }')
    if [ $((tn & 128)) != 0 ] && [ $((t0 & 128)) = 0 ] || [ "$oops" != 0 ]; then
        say "WEBLEG_HOLD the kernel after the run: tainted $tn (was $t0 at the save), $oops Oops lines since the run's start"
        return 1
    fi
    proof="WEBLEG_MARKS pid $p, $T/funeos.home there$([ "$B" = a105 ] && echo ", funeos.mode normal"), tainted $tn, no Oops since the run's start, proof ${WEBLEG_PROOF:-none}"
    say "$proof"
}

finish() {
    start_found || { say "WEBLEG_HOLD funeos did not start on the $B after the restore"; return 1; }
    if ! marks; then
        stop_player || say "WEBLEG_HOLD funeos did not stop after the marks failed"
        say "WEBLEG_HOLD funeos stopped on the $B for the hold"
        return 1
    fi
    say "WEBLEG_LEFT funeos started on the $B with its settings as found, pid $(pidof funeos)$([ "$fm" = 1 ] && echo ', companion back as found with its WEB_LEGS_NOBT phone')"
}

found() {
    fr=0 fm=0
    [ -e "$S/running" ] && fr=1
    [ -e "$S/match" ] && fm=1
    return 0
}

undo() {
    say "WEBLEG_UNDO $S has no done: the save stopped before any change but noscrob and the stop"
    grep -qx noscrob "$S/flags" 2> /dev/null || rm -f "${V:?}/noscrob"
    [ -e "$S/nodev" ] && rmdir "$V" 2> /dev/null
    found
    finish || { say "WEBLEG_HOLD the undo is not proven: $S kept"; return 1; }
    rm -rf "${S:?}"
    echo "$proof" > "$W/proven"
}

restore() {
    if [ -e "$S" ] && [ ! -e "$S/done" ]; then
        undo
        return $?
    fi
    [ ! -e "$W/wifidebug" ] || wpa_level INFO 0
    [ -e "$S/done" ] || { say "WEBLEG_RESTORE nothing saved in $S"; return 0; }
    rm -f "$W/proven"
    ok=1
    follow_stop || { fail stop "the log follower"; ok=0; }
    stop_player || { say "WEBLEG_URGENT funeos did not stop, nothing restored, $S kept"; return 1; }
    reap || { fail reap "uid $ID"; ok=0; }
    sample_stop
    if [ -e "$S/jail" ]; then
        rm -rf "${J:?}"
        [ ! -e "$J" ] || { fail rm "$J"; ok=0; }
        rmdir "$M/webleg-canary" 2> /dev/null
        [ ! -e "$S/lists.ours" ] || while read -r f; do rm -f "${f:?}"; done < "$S/lists.ours"
        sort -r "$S/jail.made" | while read -r d; do rmdir "$d" 2> /dev/null; done
        pl=$(cat "$S/lists.dir" 2> /dev/null)
        if [ -n "$pl" ] && [ -s "$S/lists.md5" ] && ! (cd "$pl" && md5sum -c "$S/lists.md5" > "$S/lists.pre" 2>&1); then
            grep -v ': OK$' "$S/lists.pre" | while read -r x; do say "WEBLEG_BAD playlist changed by the run, put back from the save: $x"; done
        fi
        if [ -n "$pl" ] && [ -d "$S/lists" ]; then
            for f in "$S"/lists/*; do
                [ ! -f "$f" ] || cp -p "$f" "$pl/" || { fail cp "$pl/${f##*/}"; ok=0; }
            done
        fi
        [ ! -e "$S/lists.made" ] || rmdir "$(cat "$S/lists.made")" 2> /dev/null
        if [ -z "$pl" ] || [ ! -s "$S/lists.md5" ]; then
            say "WEBLEG_LISTS no playlist was kept by md5"
        elif (cd "$pl" && md5sum -c "$S/lists.md5" > "$S/lists.check" 2>&1); then
            say "WEBLEG_LISTS ok $(wc -l < "$S/lists.md5") playlists"
        else
            ok=0
            say "WEBLEG_LISTS differs: $(grep -v ': OK$' "$S/lists.check" | tr '\n' ' ')"
        fi
        say "WEBLEG_JAIL $J removed, our playlists removed, made dirs [$(tr '\n' ' ' < "$S/jail.made")] removed when empty"
    fi
    find "$D" "$M/.funeos" -newer "$S/done" -type f 2> /dev/null | head -n 200 | sed 's/^/WEBLEG_NEWER /'
    rm -f "${V:?}/web" "${V:?}/funeos.tmp" "${V:?}/funeos-web.tmp" "${V:?}/funeos-web"
    rm -rf "${V:?}/webroot"
    for x in funeos-web web; do
        [ ! -e "$S/dev.$x" ] || cp -p "$S/dev.$x" "$V/$x" || { fail cp "$V/$x"; ok=0; }
    done
    [ ! -e "$S/dev.webroot" ] || cp -a "$S/dev.webroot" "$V/webroot" || { fail cp "$V/webroot"; ok=0; }
    rm -f "${V:?}/funeos-gl.tmp"
    if [ -e "$S/dev.funeos-gl" ]; then
        cp -p "$S/dev.funeos-gl" "$V/funeos-gl" || { fail cp "$V/funeos-gl"; ok=0; }
    elif [ -e "$S/made.gl.md5" ] && [ -f "$V/funeos-gl" ] && [ "$(md5sum "$V/funeos-gl" | cut -d' ' -f1)" = "$(cat "$S/made.gl.md5")" ]; then
        rm -f "${V:?}/funeos-gl"
    fi
    if [ -e "$S/dev.funeos" ]; then
        cp -p "$S/dev.funeos" "$V/funeos" || { fail cp "$V/funeos"; ok=0; }
    elif [ -e "$S/made.md5" ] && [ -f "$V/funeos" ] && [ "$(md5sum "$V/funeos" | cut -d' ' -f1)" = "$(cat "$S/made.md5")" ]; then
        rm -f "${V:?}/funeos"
    fi
    while read -r f; do
        if [ -e "$S/f/$f" ]; then
            [ -d "$D/${f%/*}" ] || [ "${f%/*}" = "$f" ] || continue
            cp -p "$S/f/$f" "$D/$f" || { fail cp "$D/$f"; ok=0; }
        elif grep -Fqx -e "$f" "$S/absent"; then
            if [ "$f" = state.json ]; then
                state_default "$D/state.json" || { fail write "$D/state.json"; ok=0; }
            else
                rm -f "${D:?}/$f"
            fi
        fi
    done < "$S/set"
    rm -rf "${D:?}/web"
    [ -e "$S/web.absent" ] || cp -a "$S/web" "$D/web" || { fail cp "$D/web"; ok=0; }
    for x in $FLAGS; do
        grep -qx "$x" "$S/flags" || rm -f "${V:?}/$x"
    done
    [ -e "$S/nodev" ] && rmdir "$V" 2> /dev/null
    if [ ! -s "$S/md5" ]; then
        say "WEBLEG_MD5 no file was saved"
    elif (cd "$D" && md5sum -c "$S/md5" > "$S/md5.check" 2>&1); then
        say "WEBLEG_MD5 ok $(wc -l < "$S/md5") files"
    else
        ok=0
        say "WEBLEG_MD5 differs: $(grep -v ': OK$' "$S/md5.check" | tr '\n' ' ')"
    fi
    sc=$(scrob_md5)
    if [ "$sc" = "$(cat "$S/scrob.md5")" ]; then
        say "WEBLEG_SCROB ok $sc"
    else
        ok=0
        say "WEBLEG_SCROB differs: before $(cat "$S/scrob.md5") now $sc"
    fi
    say "WEBLEG_WIFI before $(cat "$S/wifi.before"), after $(wifi_state)"
    [ $ok = 1 ] || { say "WEBLEG_STOP restore incomplete, $S kept, funeos stopped"; return 1; }
    found
    finish || { say "WEBLEG_HOLD restore not proven: $S kept, a rerun of restore redoes it"; return 1; }
    rm -rf "${S:?}"
    echo "$proof" > "$W/proven"
    say "WEBLEG_RESTORED dev [$(ls "$V" 2>&1 | tr '\n' ' ')]"
}

deadman() {
    un=0
    while :; do
        [ -d "$W" ] || return 0
        [ -e "$W/deadman.stop" ] && { say "WEBLEG_DEADMAN stopped"; return 0; }
        read -r u x < /proc/uptime
        u=${u%%.*}
        b=$(cat "$W/beat" 2> /dev/null)
        case $b in
            '' | *[!0-9]*)
                [ $un = 1 ] || say "WEBLEG_DEADMAN beat read '$b' at uptime $u, not a number: read again"
                un=1
                sleep 1
                continue
                ;;
        esac
        un=0
        [ $((u - b)) -lt "$BEAT_S" ] || break
        sleep 5
    done
    say "WEBLEG_DEADMAN beat $b read at uptime $u: age $((u - b)) s, the bound $BEAT_S s"
    { echo "uptime $u, beat $b, age $((u - b)) s" > "$W/deadman.fired.$$" && mv "$W/deadman.fired.$$" "$W/deadman.fired"; } ||
        say "WEBLEG_DEADMAN $W/deadman.fired not written"
    if [ "$(cat "$lock/owner" 2> /dev/null)" != "$O" ] && [ "$(cat "$lock/busy" 2> /dev/null)" != "$O" ]; then
        say "WEBLEG_DEADMAN no host beat for $BEAT_S s, but the device lock is not $O's: no restore, $S stays"
        follow_stop
        return 1
    fi
    say "WEBLEG_DEADMAN no host beat for $BEAT_S s, restoring"
    busy_take restore || return 1
    proof=
    restore
    rc=$?
    busy_drop
    if [ $rc != 0 ] || [ -z "$proof" ] || [ "$(cat "$W/proven" 2> /dev/null)" != "$proof" ]; then
        say "WEBLEG_DEADMAN restore rc $rc, not proven$([ $rc != 0 ] || echo ": no proof of its own in $W/proven"), the device lock stays $O's"
        return 1
    fi
    if [ "$MADE" = 1 ] && [ "$(cat "$lock/owner" 2> /dev/null)" = "$O" ]; then
        rm -rf "${lock:?}"
        say "WEBLEG_DEADMAN restore proven, the device lock freed"
    elif [ "$(cat "$lock/busy" 2> /dev/null)" = "$O" ]; then
        rm -f "${lock:?}/busy"
        say "WEBLEG_DEADMAN restore proven, the busy mark freed"
    else
        say "WEBLEG_DEADMAN restore proven, the device lock no longer $O's"
    fi
}

helper() {
    p=$1
    echo "root $(readlink "/proc/$p/root")"
    echo "exe $(readlink "/proc/$p/exe")"
    grep -E '^(Name|PPid|Uid|Gid|Groups|NoNewPrivs|CapEff|VmPeak|VmHWM|VmRSS|Threads):' "/proc/$p/status"
    echo "oom_score_adj $(cat "/proc/$p/oom_score_adj")"
    echo "stat $(cat "/proc/$p/stat")"
    sed 's/^/limits /' "/proc/$p/limits"
    for f in /proc/"$p"/fd/*; do
        echo "fd ${f##*/} $(readlink "$f")"
    done
}

verb=$1
shift
case $verb in
    save | start | restore)
        busy_take "$verb" || exit 1
        $verb "$@"
        rc=$?
        if [ $verb = save ] && [ $rc != 0 ] && [ $rc != 3 ] && [ -e "$S" ] && [ ! -e "$S/done" ]; then
            if ! undo; then
                rc=6
            fi
        fi
        busy_drop
        say "WEBLEG_END $verb rc $rc"
        exit $rc
        ;;
    deadman) deadman ;;
    arm) deadman_start ;;
    btcheck) bt_run ;;
    wifi) wifi_state ;;
    uids) uids ;;
    reap) reap ;;
    helper) helper "$@" ;;
    loglevel) wpa_level "$@" ;;
    cardprep | cardlists | partsflag)
        busy_take "$verb" || exit 1
        $verb
        rc=$?
        busy_drop
        say "WEBLEG_END $verb rc $rc"
        exit $rc
        ;;
    sample) sample "$@" ;;
    samplestop) sample_stop ;;
    follow) follow "$@" ;;
    followloop) followloop ;;
    followed) followed "$@" ;;
    followstop) follow_stop ;;
    imagever) imagever ;;
    *) echo "usage: web-legs-unit.sh save DEV_KIB OTHER_KIB EXEMPT|start|restore|deadman|arm|btcheck|wifi|uids|reap|helper PID|loglevel LEVEL SECS|cardprep|cardlists|partsflag|sample OUT PERIOD_MS PID [GONE_DIR]|samplestop|follow end|all|followed count|rots|LINES|followstop" >&2; exit 2 ;;
esac
