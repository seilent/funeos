#!/bin/sh

r=${FUNEOS_ROOT:-}
t=$r/tmp
d=$r/data/funeos
lock=$t/funeos.launcher.lock
tick=$t/funeos.tick
log=$t/funeos.log
runs=$d/runs
crashes=$t/funeos.crashes
g=$r/sys/class/android_usb/android0
lun=$g/f_mass_storage/lun/file
usb=$r/sys/class/power_supply/usb/online
child=
seen_h=0
seen_s=0
fifo=0
if [ -r "$r/usr/share/funeos/stockrule.sh" ]; then
    . "$r/usr/share/funeos/stockrule.sh"
else
    stock_rule() { return 0; }
fi

say() {
    local up x
    read up x < /proc/uptime
    echo "$up funeos.sh[$$]: $*" >> "$log"
}

num() {
    local v=
    [ -r "$1" ] && read -r v < "$1"
    case $v in
        ''|*[!0-9]*|0?*) v=0 ;;
        ??????????*) v=999999999 ;;
    esac
    echo "$v"
}

put() {
    echo "$2" > "$1.$$.tmp" && mv -f "$1.$$.tmp" "$1"
}

put_n() {
    [ "$(num "$runs")" = "$1" ] && [ -e "$runs" ] && return 0
    echo "$1" > "$runs.$$.tmp" && sync && mv -f "$runs.$$.tmp" "$runs" && sync
}

alive() {
    local a b s x
    [ -n "$1" ] && [ -r "/proc/$1/stat" ] || return 1
    read -r a b s x < "/proc/$1/stat" || return 1
    [ "$s" != Z ] || return 1
    case $(tr '\0' ' ' < "/proc/$1/cmdline") in
        *funeos*) return 0 ;;
    esac
    return 1
}

live_launcher() {
    local p
    p=$(cat "$lock/pid" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null
}

launcher_child() {
    local i
    for i in 1 2 3 4 5 6 7 8 9 10; do
        q=$(cat "$lock/child" 2>/dev/null)
        alive "$q" && return 0
        live_launcher || return 1
        sleep 0.2
    done
    return 1
}

poll() {
    if [ $fifo = 1 ]; then
        read -t 2 x <&3
        return
    fi
    sleep 2
    return 1
}

lock_take() {
    local i p q s
    for i in 1 2 3; do
        if mkdir "$lock" 2>/dev/null; then
            echo $$ > "$lock/pid.tmp" && mv "$lock/pid.tmp" "$lock/pid" && return 0
            return 1
        fi
        sleep 2
        p=$(cat "$lock/pid" 2>/dev/null)
        if [ -n "$p" ] && kill -0 "$p" 2>/dev/null; then
            return 1
        fi
        s=$lock.stale.$$
        mv "$lock" "$s" 2>/dev/null || continue
        q=$(cat "$s/pid" 2>/dev/null)
        if [ "$q" != "$p" ]; then
            [ -e "$lock" ] || mv "$s" "$lock"
            continue
        fi
        q=$(cat "$s/child" 2>/dev/null)
        if alive "$q"; then
            say "stale lock of $p, killing orphan $q"
            kill -9 "$q"
        fi
        rm -rf "$s"
    done
    return 1
}

marks() {
    if [ $seen_h = 0 ] && [ -e "$t/funeos.healthy" ]; then
        seen_h=1
        put_n 0
        : > "$t/funeos.n0"
        say healthy
    fi
    if [ $seen_s = 0 ] && [ -e "$t/funeos.stop" ]; then
        seen_s=1
        put_n 0
        : > "$t/funeos.n0"
        say stop
    fi
}

on_term() {
    if alive "$child"; then
        : > "$t/funeos.stop"
        kill -TERM "$child"
    fi
    say term
    exit 0
}

stock() {
    local off=0 gone=0
    put "$lock/mode" stock
    say stock
    setsid sh "$r/usr/libexec/funeos-bt/funeos-bt" handoff 3>&- < /dev/null > /dev/null 2>&1 &
    while [ -n "$(cat "$lun" 2>/dev/null)" ] && [ $off -lt 3 ] && [ $gone -lt 3 ]; do
        poll
        off=$((off + 1))
        [ "$(cat "$usb" 2>/dev/null)" = 0 ] || off=0
        gone=$((gone + 1))
        [ "$(cat "$g/state" 2>/dev/null)" = DISCONNECTED ] || gone=0
    done
    if [ -n "$(cat "$lun" 2>/dev/null)" ]; then
        echo > "$lun"
        say "lun cleared"
    fi
    if [ -d "$r/mnt/sd_0" ] && ! grep -q " /mnt/sd_0 " "$r/proc/mounts" 2>/dev/null; then
        rmdir "$r/mnt/sd_0" 2>/dev/null && say "stray /mnt/sd_0 removed"
    fi
    gadget
    exec 3>&-
    exec "$r/usr/bin/hiby_player.sh"
}

gadget() {
    [ -w "$g/functions" ] || return 0
    case $(cat "$g/functions") in
        *uac_sa*) ;;
        *adb*) [ "$(cat "$g/enable" 2>/dev/null)" = 0 ] || return 0 ;;
    esac
    echo 0 > "$g/enable"
    echo 18d1 > "$g/idVendor"
    echo d002 > "$g/idProduct"
    echo mass_storage,adb > "$g/functions"
    echo 0 > "$g/bDeviceClass"
    echo 0 > "$g/bDeviceSubClass"
    echo 0 > "$g/bDeviceProtocol"
    echo 1 > "$g/enable"
    say "gadget restored"
}

watch() {
    local last= polls=0 limit=10 seq rc
    while alive "$child"; do
        poll
        rc=$?
        marks
        [ $rc = 1 ] || continue
        seq=
        [ -r "$t/funeos.hb" ] && read -r seq < "$t/funeos.hb"
        if [ -n "$seq" ] && [ "$seq" != "$last" ]; then
            last=$seq
            polls=0
            limit=5
        else
            polls=$((polls + 1))
        fi
        if [ $polls -ge $limit ]; then
            say "no heartbeat for $polls polls, killing $child"
            kill -9 "$child"
        fi
    done
    wait "$child"
    status=$?
    marks
}

launch() {
    local n c mode bin arg p
    cd /
    mkdir -p "$t" "$d"
    lock_take || exit 0
    trap on_term TERM
    rm -f "$tick"
    mkfifo "$tick"
    [ -p "$tick" ] && exec 3<> "$tick" && fifo=1
    [ -e "$t/funeos.booted" ] || : > "$t/funeos.booted"
    while :; do
        [ -e "$d/stock" ] && stock
        if [ -e "$t/funeos.restart" ]; then
            put_n 0
            put "$crashes" 0
        fi
        n=$(num "$runs")
        c=$(num "$crashes")
        if stock_rule || [ $c -ge 8 ]; then
            say "n $n c $c"
            stock
        fi
        mode=normal
        if [ $n = 2 ] || [ $c -ge 5 ]; then
            mode=safe
        fi
        rm -f "$t/funeos.stop" "$t/funeos.restart" "$t/funeos.healthy" "$t/funeos.n0" "$t/funeos.poweroff" \
            "$t/funeos.recovery" "$t/funeos.hb"
        seen_h=0
        seen_s=0
        put_n $((n + 1))
        gadget
        for p in $(pidof adbd sys_server); do
            echo -1000 2> /dev/null > "/proc/$p/oom_score_adj"
        done
        bin=$r/usr/bin/funeos
        [ -x "$d/dev/funeos" ] && bin=$d/dev/funeos
        arg=
        [ $mode = safe ] && arg=--safe
        p=$(wc -c 2> /dev/null < "$log")
        [ "${p:-0}" -gt 262144 ] && mv -f "$log" "$log.1"
        FUNEOS_SYS=1 "$bin" $arg 3>&- < /dev/null >> "$log" 2>&1 &
        child=$!
        put "$lock/child" "$child"
        say "start $child $bin $arg n $((n + 1)) c $c"
        watch
        rm -f "$lock/child"
        child=
        if [ -e "$t/funeos.restart" ]; then
            say "exit $status, restart"
            continue
        fi
        if [ -e "$t/funeos.recovery" ]; then
            put_n 0
            say "exit $status, recovery"
            rm -rf "$lock"
            echo recovery > "$r/proc/jz/reset/reset"
            "$r/sbin/reboot"
            exit 0
        fi
        if [ -e "$t/funeos.poweroff" ]; then
            put_n 0
            say "exit $status, poweroff"
            rm -rf "$lock"
            "$r/sbin/poweroff"
            exit 0
        fi
        if [ -e "$t/funeos.stop" ]; then
            say "exit $status, stopped"
            rm -rf "$lock"
            exit 0
        fi
        c=$((c + 1))
        put "$crashes" "$c"
        say "exit $status, healthy $seen_h, c $c"
    done
}

cmd_restart() {
    local i q
    mkdir -p "$t"
    if live_launcher; then
        if [ "$(cat "$lock/mode" 2>/dev/null)" = stock ]; then
            echo "funeos.sh: stock mode, restart refused" >&2
            exit 1
        fi
        : > "$t/funeos.restart"
        launcher_child || exit 0
        : > "$t/funeos.restart"
        kill -TERM "$q"
        exit 0
    fi
    : > "$t/funeos.restart"
    nohup setsid sh "$0" > /dev/null 2>&1 < /dev/null &
    for i in 1 2 3 4 5 6; do
        sleep 1
        live_launcher && exit 0
    done
    echo "funeos.sh: no launcher" >&2
    exit 1
}

cmd_stop() {
    local q
    : > "$t/funeos.stop"
    launcher_child || exit 0
    : > "$t/funeos.stop"
    kill -TERM "$q"
    exit 0
}

cmd_shutdown() {
    local i q
    [ "$(cat "$lock/mode" 2>/dev/null)" = stock ] && exit 0
    : > "$t/funeos.stop"
    launcher_child || exit 0
    put_n 0
    : > "$t/funeos.stop"
    kill -TERM "$q"
    for i in 1 2 3 4 5 6 7 8 9 10; do
        alive "$q" || exit 0
        sleep 0.5
    done
    kill -9 "$q"
    for i in 1 2 3 4 5; do
        alive "$q" || exit 0
        sleep 0.2
    done
    exit 0
}

case ${1:-} in
    '') launch ;;
    restart) cmd_restart ;;
    stop) cmd_stop ;;
    shutdown) cmd_shutdown ;;
    *) echo "usage: funeos.sh [restart|stop|shutdown]" >&2; exit 2 ;;
esac
