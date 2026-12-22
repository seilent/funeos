#!/bin/sh

umask 077
D=$(cd "$(dirname "$0")" && pwd)
SD=${FUNEOS_WIFI_SD:-/usr/data/mnt/sd_0}
O=$D/out
RUN=/run/funeos-wifi
CONF=$RUN/wpa.conf
BT=/usr/libexec/funeos-bt/funeos-bt
export FUNEOS_WIFI_DEV=1 FUNEOS_WIFI_RUN=$RUN FUNEOS_WIFI_CONF=$CONF FUNEOS_WIFI_LOG=$RUN/helper.log FUNEOS_WIFI_SCRIPT=$D/udhcpc.script
H="sh $D/funeos-wifi"
W="$D/wpaprobe $RUN/ctrl/wlan0 $RUN"

redact() {
    awk -v a="$SD/wifi.txt" -v b="$SD/wifi-2g.txt" '
        function load(f, tag,   l) {
            while ((getline l < f) > 0) {
                sub(/\r$/, "", l)
                if (l ~ /^password=/ && length(l) > 9) { n++; s[n] = substr(l, 10); t[n] = "<psk>" }
                else if (l ~ /^ssid=/ && length(l) > 5) { m++; q[m] = substr(l, 6); r[m] = "<" tag ">" }
            }
            close(f)
        }
        function cut(x, y,   j) {
            while ((j = index($0, x)) > 0) $0 = substr($0, 1, j - 1) y substr($0, j + length(x))
        }
        BEGIN { load(a, "ssid5"); load(b, "ssid2") }
        {
            for (i = 1; i <= n; i++) cut(s[i], t[i])
            for (i = 1; i <= m; i++) cut(q[i], r[i])
            print
            fflush()
        }'
}

if [ "$1" != inner ]; then
    mkdir -p "$O"
    sh "$0" inner "$@" 2>&1 | redact
    exit 0
fi
shift

cs() {
    local u x
    read u x < /proc/uptime
    echo "${u%.*}${u#*.}"
}

say() {
    local u x
    read u x < /proc/uptime
    echo "== $u $*"
}

c() {
    echo "\$ $*"
    "$@" 2>&1
    echo "rc $?"
}

mem() {
    awk '/^MemAvailable/ {print $2}' /proc/meminfo
}

ms() {
    echo $((($2 - $1) * 10))
}

last=$(dmesg | tail -n 1 | sed -n 's/^\[ *\([0-9.]*\)\].*/\1/p')
dm() {
    local l
    l=$(dmesg | tail -n 1 | sed -n 's/^\[ *\([0-9.]*\)\].*/\1/p')
    dmesg | awk -v t="${last:-0}" '{ s = $0; sub(/^\[ */, "", s); sub(/\].*/, "", s); if (s + 0 > t + 0) print "dmesg " $0 }'
    last=$l
}

state() {
    local r
    echo "wlan0 flags $(cat /sys/class/net/wlan0/flags) oper $(cat /sys/class/net/wlan0/operstate) addr $(cat /sys/class/net/wlan0/address)"
    for r in /sys/class/rfkill/rfkill*; do
        echo "${r##*/} $(cat "$r/name") $(cat "$r/type") $(cat "$r/state")"
    done
    echo "pids wpa $(pidof wpa_supplicant) udhcpc $(pidof udhcpc)"
    echo "MemAvailable $(mem) kB"
}

ack() {
    local i=0
    [ -n "$FUNEOS_WIFI_ACK" ] || return 0
    echo "$1" > "$O/want"
    while [ "$(cat "$O/ack" 2>/dev/null)" != "$1" ]; do
        i=$((i + 1))
        if [ $i -ge 200 ]; then
            say "ACK MISSING $1"
            finish 1
        fi
        sleep 0.1
    done
    echo "adb ack $1"
}

net() {
    local f=$SD/$1 l s= p=
    while IFS= read -r l || [ -n "$l" ]; do
        l=${l%"$(printf '\r')"}
        case $l in
            ssid=*) s=${l#ssid=} ;;
            password=*) p=${l#password=} ;;
        esac
    done < "$f"
    [ -n "$s" ] || { echo "no ssid in $1"; return 1; }
    {
        echo "network={"
        echo "	ssid=\"$s\""
        if [ -n "${2:-$p}" ]; then
            echo "	psk=\"${2:-$p}\""
        else
            echo "	key_mgmt=NONE"
        fi
        echo "}"
    } >> "$CONF"
    echo "network block from $1${2:+ with an invented passphrase}"
}

conf() {
    mkdir -p "$RUN"
    (umask 077; printf 'ctrl_interface=%s/ctrl\nupdate_config=1\n' "$RUN" > "$CONF")
}

kids() {
    local f p x pp
    for f in /proc/[0-9]*/stat; do
        read -r p x x pp x < "$f" 2>/dev/null || continue
        [ "$pp" = "$1" ] && echo "$p"
    done
}

byname() {
    local f p
    for f in /proc/[0-9]*/cmdline; do
        p=${f#/proc/}
        p=${p%/cmdline}
        case $(tr '\0' ' ' 2>/dev/null < "$f") in
            *"$1"*) [ "$p" != $$ ] && echo "$p" ;;
        esac
    done
}

monstart() {
    $W mon "$RUN/stall-$1" > "$O/$P-mon-$1.raw" 2>&1 &
    sleep 0.5
    echo "mon $1 pid $! $(head -n 1 "$O/$P-mon-$1.raw")"
}

monstop() {
    local p
    for p in $(byname "wpaprobe $RUN/ctrl/wlan0 $RUN mon"); do
        kill "$p" 2>/dev/null
    done
    sleep 0.3
}

monshow() {
    redact < "$O/$P-mon-$1.raw" | sed "s/^/mon $1 /" | grep -v 'CTRL-EVENT-BSS-'
    echo "mon $1 bss events: added $(grep -c CTRL-EVENT-BSS-ADDED "$O/$P-mon-$1.raw") removed $(grep -c CTRL-EVENT-BSS-REMOVED "$O/$P-mon-$1.raw")"
}

waitev() {
    local f=$O/$P-mon-$1.raw from=$2 what=$3 n=$(($4 * 10)) i=0
    while [ $i -lt $n ]; do
        tail -n +$((from + 1)) "$f" | grep -q -- "$what" && return 0
        i=$((i + 1))
        sleep 0.1
    done
    return 1
}

lines() {
    wc -l < "$O/$P-mon-$1.raw"
}

rss() {
    local n p
    for n in wpa_supplicant udhcpc; do
        for p in $(pidof $n); do
            echo "$n $p VmRSS $(awk '/^VmRSS/ {print $2}' /proc/$p/status) kB Pss $(awk '/^Pss:/ {s += $2} END {print s}' /proc/$p/smaps 2>/dev/null) kB"
        done
    done
}

scan() {
    local from
    from=$(lines A)
    echo "SCAN $($W cmd 2000 SCAN)"
    if waitev A "$from" 'CTRL-EVENT-SCAN-RESULTS\|CTRL-EVENT-SCAN-FAILED' 15; then
        echo "scan done, added $(tail -n +$((from + 1)) "$O/$P-mon-A.raw" | grep -c BSS-ADDED) removed $(tail -n +$((from + 1)) "$O/$P-mon-A.raw" | grep -c BSS-REMOVED)"
    else
        echo "scan: no result event in 15 s"
    fi
}

walk() {
    $W walk > "$O/$P-walk-$1.raw" 2>&1
    grep -v '^bss ' "$O/$P-walk-$1.raw"
    awk -F'\t' '/^bss / {
            split("", v)
            for (i = 1; i <= NF; i++) { k = $i; sub(/^bss /, "", k); split(k, kv, "="); v[kv[1]] = substr(k, length(kv[1]) + 2) }
            band = v["freq"] >= 5000 ? "5g" : "2g"; nb[band]++; fr[v["freq"]]++
            f = v["flags"]; sec = "open"
            if (f ~ /WEP/) sec = "wep"
            if (f ~ /PSK/) sec = "psk"
            if (f ~ /SAE/ && f !~ /PSK/) sec = "sae-only"
            else if (f ~ /SAE/) sec = "psk+sae"
            if (f ~ /PSK-SHA256/ && f !~ /-PSK-CCMP|-PSK\+|-PSK-TKIP/) sec = "psk-sha256-only"
            if (f ~ /EAP/) sec = "eap"
            ns[sec]++
            if (v["ssid"] == "" || v["ssid"] ~ /^(\\x00)+$/) hidden++
        }
        END {
            for (b in nb) printf "band %s %d\n", b, nb[b]
            for (s in ns) printf "security %s %d\n", s, ns[s]
            printf "hidden %d\nfreqs", hidden
            for (x in fr) printf " %s", x
            printf "\n"
        }' "$O/$P-walk-$1.raw"
    redact < "$O/$P-walk-$1.raw" | grep -E 'ssid=<ssid[25]>' | sed 's/bssid=[^	]*/bssid=<bssid>/' | tr '\t' ' '
}

bsstable() {
    $W walk > "$RUN/walk.raw" 2>&1
    grep -v '^bss ' "$RUN/walk.raw"
    awk -F'\t' '/^bss / {
            split("", v)
            for (i = 1; i <= NF; i++) { k = $i; sub(/^bss /, "", k); split(k, kv, "="); v[kv[1]] = substr(k, length(kv[1]) + 2) }
            g = v["flags"]
            if (g == "") g = "-"
            print v["id"] "\t" v["freq"] "\t" v["level"] "\t" g "\t" v["ssid"]
        }' "$RUN/walk.raw" | while IFS="$(printf '\t')" read -r id f l g s; do
        echo "bss $1 id=$id bssid=<bssid> freq=$f level=$l flags=$g ssid=${#s}:$(printf '%s' "$s" | md5sum | cut -c1-6)"
    done
    rm -f "$RUN/walk.raw"
}

wstatus() {
    $W cmd 2000 STATUS | grep -E '^(wpa_state|freq|key_mgmt|pairwise_cipher|group_cipher|pmf|ip_address|ssid|id)='
}

panic_set() {
    [ -f "$D/panic.orig" ] || echo "$(cat /proc/sys/kernel/panic) $(cat /proc/sys/kernel/panic_on_oops)" > "$D/panic.orig"
    echo 5 > /proc/sys/kernel/panic
    echo 1 > /proc/sys/kernel/panic_on_oops
    echo "panic $(cat /proc/sys/kernel/panic) panic_on_oops $(cat /proc/sys/kernel/panic_on_oops) (read before: $(cat "$D/panic.orig"))"
}

panic_reset() {
    local a b
    read a b < "$D/panic.orig"
    echo "$a" > /proc/sys/kernel/panic
    echo "$b" > /proc/sys/kernel/panic_on_oops
    echo "panic reset to $(cat /proc/sys/kernel/panic) $(cat /proc/sys/kernel/panic_on_oops)"
}

finish() {
    [ -n "$G" ] && kill "$G" 2>/dev/null
    for p in $(byname funeos-play) $(byname "wget -q -O /dev/null"); do kill "$p" 2>/dev/null; done
    monstop
    [ -f "$O/btup" ] && { say "bt stop"; sh $BT stop; echo "bt stop rc $?"; rm -f "$O/btup"; }
    say "down"
    $H down
    [ -f "$RUN/helper.log" ] && redact < "$RUN/helper.log" > "$O/$P-helper.log"
    for n in wpa_supplicant udhcpc; do
        [ -f "$RUN/$n.log" ] && redact < "$RUN/$n.log" > "$O/$P-$n.log"
    done
    for f in "$O/$P"-*.raw; do
        [ -f "$f" ] && redact < "$f" > "$f.r" && mv -f "$f.r" "$f"
    done
    rm -rf "$RUN" /tmp/wpa_ctrl_*
    state
    dm
    panic_reset
    say "PROBE END ${1:-0}"
    exit 0
}

guard() {
    (
        t=0
        while [ $t -lt $1 ]; do
            sleep 1
            t=$((t + 1))
            m=$(mem)
            [ "$m" -lt 8192 ] && { say "MEMSTOP $m kB"; break; }
        done
        [ $t -ge $1 ] && say "DEADLINE $1 s"
        read -r me x < /proc/self/stat
        kill -9 $$ 2>/dev/null
        for k in $(kids $$); do
            [ "$k" != "$me" ] && kill -9 "$k" 2>/dev/null
        done
        G=
        finish 2
    ) &
    G=$!
}

fw() {
    local f
    for f in firmware_path nvram_path clm_path op_mode info_string; do
        echo "cywdhd $f: $(cat /sys/module/cywdhd/parameters/$f 2>/dev/null)"
    done
    dmesg | grep -i -E 'firmware|nvram|ccode|country|clm|Driver:|version' | tail -n 20 | sed 's/^/fw /'
}

gpio() {
    local o v
    for o in 00 10 20 30 40; do
        v=$(busybox devmem 0x100100$o 32)
        echo "PA+0x$o $v PA18 $((($v >> 18) & 1)) PA19 $((($v >> 19) & 1))"
    done
}

up() {
    local a b
    a=$(cs)
    $H up
    b=$(cs)
    echo "up $(ms $a $b) ms"
}

join() {
    local a b c from
    from=$(lines A)
    a=$(cs)
    $W cmd 2000 RECONFIGURE
    if waitev A "$from" 'CTRL-EVENT-CONNECTED' "${1:-30}"; then
        b=$(cs)
        echo "connected $(ms $a $b) ms after RECONFIGURE"
        [ -n "$USR1" ] && kill -USR1 "$(cat "$RUN/udhcpc.pid")" && echo "udhcpc USR1 sent"
        i=0
        while [ ! -f "$RUN/lease" ] && [ $i -lt 150 ]; do
            sleep 0.1
            i=$((i + 1))
        done
        c=$(cs)
        [ -f "$RUN/lease" ] && echo "lease $(ms $b $c) ms after CONNECTED: $(tr '\n' ' ' < "$RUN/lease")" || echo "no lease 15 s after CONNECTED"
        return 0
    fi
    echo "no CONNECTED in ${1:-30} s"
    return 1
}

gw() {
    awk '/^router/ {print $2}' "$RUN/lease" 2>/dev/null
}

gone() {
    local i=0
    while [ -n "$(pidof wpa_supplicant udhcpc)" ] && [ $i -lt 30 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    echo "daemons gone $((i * 100)) ms after down: $([ -z "$(pidof wpa_supplicant udhcpc)" ] && echo yes || echo no)"
}

p1() {
    local n=${1:-20} i=1
    say "p1 $n cycles"
    mount | grep -E ' /run | /tmp '
    echo "mac before: wlan0 $(cat /sys/class/net/wlan0/address) bcm_mac_address $(cat /sys/module/cywdhd/parameters/bcm_mac_address)"
    state
    dm
    while [ $i -le $n ]; do
        say "cycle $i up"
        up
        state
        dm
        [ $i = 1 ] && { echo "mac after first up: wlan0 $(cat /sys/class/net/wlan0/address)"; fw; }
        ack "$i up"
        say "cycle $i down"
        $H down
        gone
        state
        dm
        ack "$i down"
        i=$((i + 1))
    done
}

p3() {
    local n=${1:-3} i=1
    say "p3 $n scans"
    up
    monstart A
    sleep 3
    say "p2 idle"
    rss
    while [ $i -le $n ]; do
        say "scan $i"
        scan
        walk $i
        dm
        i=$((i + 1))
    done
    say "p2 after scans"
    rss
    say "p11 channels"
    $W cmd 2000 "GET_CAPABILITY channels"
    $W cmd 2000 "GET_CAPABILITY freq" | head -n 20
    fw
    monshow A
}

p4() {
    say "p4 gpio, radio as found"
    state
    gpio
    say "down, rfkill blocked"
    $H down
    state
    gpio
    say "rfkill unblocked, wlan0 down"
    for r in /sys/class/rfkill/rfkill*; do
        [ "$(cat $r/type)" = wlan ] && echo 1 > $r/state
    done
    sleep 1
    gpio
    say "ifconfig wlan0 up"
    a=$(cs)
    ifconfig wlan0 up
    b=$(cs)
    echo "ifconfig wlan0 up rc $? $(ms $a $b) ms"
    sleep 1
    gpio
    dm
    say "ifconfig wlan0 down, rfkill unblocked"
    a=$(cs)
    ifconfig wlan0 down
    b=$(cs)
    echo "ifconfig wlan0 down $(ms $a $b) ms"
    sleep 1
    gpio
    say "helper up"
    up
    gpio
    say "helper down"
    $H down
    sleep 1
    gpio
    state
    dm
}

p6() {
    say "p6 join"
    conf
    up
    monstart A
    net wifi-2g.txt
    join 30 || return 0
    wstatus
    $W cmd 2000 SIGNAL_POLL
    c ping -c 3 -W 2 "$(gw)"
    c nslookup example.org
    say "save config"
    $W cmd 2000 SAVE_CONFIG
    c ls -l "$CONF"
    echo "psk lines in the saved config: $(grep -c 'psk=' "$CONF")"
    dm
    monshow A
}

p6u() {
    USR1=1
    p6
}

p6nf() {
    say "p6nf 5 GHz network only"
    conf
    up
    monstart A
    net wifi.txt
    join 25
    wstatus
    monshow A
}

p15() {
    say "p15 wrong password"
    conf
    up
    monstart A
    net wifi-2g.txt funeoswrong1
    join 40
    wstatus
    grep -h -i -E 'incorrect|WRONG_KEY|reason=|TEMP-DISABLED' "$RUN/wpa_supplicant.log" | redact
    monshow A
}

p8() {
    local i
    say "p8 monitor stall"
    for f in /proc/sys/net/unix/max_dgram_qlen /proc/sys/net/core/wmem_default /proc/sys/net/core/rmem_default /proc/sys/net/core/wmem_max; do
        echo "$f $(cat $f)"
    done
    up
    monstart A
    monstart B
    sleep 1
    say "stall B 10 s with scans"
    touch "$RUN/stall-B"
    i=0
    while [ $i -lt 5 ]; do
        scan
        sleep 1
        i=$((i + 1))
    done
    rm -f "$RUN/stall-B"
    sleep 12
    say "stall B 60 s with BSS_FLUSH and scans"
    touch "$RUN/stall-B"
    i=0
    while [ $i -lt 12 ]; do
        $W cmd 2000 "BSS_FLUSH 0" > /dev/null
        scan
        i=$((i + 1))
    done
    rm -f "$RUN/stall-B"
    say "stall end, wait 15 s"
    sleep 15
    scan
    sleep 2
    grep -h -E 'Detach monitor|CTRL_IFACE' "$RUN/wpa_supplicant.log" | sed 's/^/wpa /'
    echo "ping on a new client: $($W cmd 2000 PING)"
    monshow A
    monshow B
}

p9() {
    local a b
    say "p9 up with stdout a pipe"
    a=$(cs)
    $H up | cat > "$O/p9-up.out"
    b=$(cs)
    echo "up through a pipe returned after $(ms $a $b) ms: $(cat "$O/p9-up.out")"
    echo "udhcpc $(pidof udhcpc) wpa $(pidof wpa_supplicant)"
    a=$(cs)
    $H up | cat > "$O/p9-up.out"
    b=$(cs)
    echo "second up through a pipe $(ms $a $b) ms: $(cat "$O/p9-up.out")"
    a=$(cs)
    $H status | cat
    $H dhcp | cat
    b=$(cs)
    echo "status and dhcp $(ms $a $b) ms, udhcpc now $(pidof udhcpc)"
    a=$(cs)
    $H down | cat
    b=$(cs)
    echo "down through a pipe $(ms $a $b) ms"
    state
}

p12() {
    local p
    say "p12 attach after a crash"
    up
    monstart A
    monstart C
    sleep 1
    p=$(byname "mon $RUN/stall-C")
    kill -9 $p
    echo "client C $p killed, sockets left: $(ls $RUN | grep -c '^funeos-')"
    monstart D
    echo "D status: $($W cmd 2000 STATUS | grep wpa_state)"
    scan
    p=$(pidof wpa_supplicant)
    kill -9 $p
    sleep 0.5
    echo "wpa $p killed, ctrl socket left: $(ls -l $RUN/ctrl 2>&1 | tail -n +2)"
    echo "udhcpc still $(pidof udhcpc)"
    "wpa_supplicant" -t -Dnl80211 -iwlan0 -c "$CONF" 3>&- < /dev/null >> "$RUN/wpa_supplicant.log" 2>&1 &
    echo "$! wpa_supplicant -t -Dnl80211 -iwlan0 -c $CONF" > "$RUN/wpa_supplicant.pid"
    sleep 2
    echo "restart: ping $($W cmd 2000 PING)"
    grep -h -E 'ctrl_iface exists|in use|leftover|Failed to initialize control' "$RUN/wpa_supplicant.log" | sed 's/^/wpa /'
    sleep 6
    monshow A
    monshow D
}

p17() {
    local p s n=0
    say "p17 stale client sockets"
    up
    monstart X
    sleep 1
    p=$(byname "mon $RUN/stall-X")
    s=$(sed -n 's/.*attach ok //p' "$O/$P-mon-X.raw")
    kill -9 $p
    echo "X $p killed, file $s left: $([ -S "$s" ] && echo yes || echo no)"
    monstart A
    while [ $n -lt 8 ]; do
        scan
        n=$((n + 1))
        grep -q "Detach monitor.*${s##*/}" "$RUN/wpa_supplicant.log" && break
    done
    echo "after $n scans: $(grep -c "Detach monitor.*${s##*/}" "$RUN/wpa_supplicant.log") detach lines for X"
    monstart Y
    sleep 1
    p=$(byname "mon $RUN/stall-Y")
    s=$(sed -n 's/.*attach ok //p' "$O/$P-mon-Y.raw")
    kill -9 $p
    rm -f "$s"
    echo "Y $p killed, file removed"
    scan
    sleep 1
    echo "Y detach lines: $(grep -c "Detach monitor.*${s##*/}" "$RUN/wpa_supplicant.log")"
    grep -h 'Detach monitor' "$RUN/wpa_supplicant.log" | sed 's/^/wpa /'
}

btstate() {
    echo "bt rfkill0 $(cat /sys/class/rfkill/rfkill0/state) hci0 $([ -e /sys/class/bluetooth/hci0 ] && echo yes || echo no) bluetoothd $(pidof bluetoothd) bluealsad $(pidof bluealsad) powered $(dbus-send --system --print-reply --dest=org.bluez /org/bluez/hci0 org.freedesktop.DBus.Properties.Get string:org.bluez.Adapter1 string:Powered 2>&1 | awk '/boolean/ {print $3}')"
}

btinit() {
    local i=0
    ( setsid sh $BT init < /dev/null > /dev/null 2>&1 & )
    while [ ! -e /tmp/funeos/funeos-bt.ok ] && [ $i -lt 150 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    echo "bt init $([ -e /tmp/funeos/funeos-bt.ok ] && echo ok || echo failed) after $((i * 100)) ms"
}

p5() {
    local i=1 ip
    say "p5 bluetooth with wifi"
    sh $BT stop
    touch "$O/btup"
    btinit
    sh $BT role sink
    echo "role sink rc $?"
    dbus-send --system --print-reply --dest=org.bluez /org/bluez/hci0 org.freedesktop.DBus.Properties.Set string:org.bluez.Adapter1 string:Powered variant:boolean:true > /dev/null 2>&1
    sleep 1
    btstate
    while [ $i -le 10 ]; do
        say "wifi cycle $i with the bt stack up"
        up
        monstart A
        scan
        monstop
        $H down
        btstate
        i=$((i + 1))
    done
    dm
    say "reverse: bt stop and init while associated"
    conf
    up
    monstart A
    net wifi-2g.txt
    join 30 || return 0
    ip=$(awk '/^ip/ {print $2}' "$RUN/lease")
    wstatus | grep wpa_state
    sh $BT stop
    echo "bt stop rc $?"
    btstate
    wstatus | grep wpa_state
    btinit
    sh $BT role sink
    btstate
    sleep 2
    wstatus | grep wpa_state
    echo "lease ip before $ip now $(awk '/^ip/ {print $2}' "$RUN/lease") wlan0 $(ip -4 addr show wlan0 | awk '/inet / {print $2}')"
    c ping -c 3 -W 2 "$(gw)"
    say "scans with the stack up"
    scan
    scan
    btstate
    dm
    monshow A
}

dhd() {
    local f p n
    for f in dhd_dpc_prio dhd_rxf_prio dhd_watchdog_prio dhd_dpcpoll; do
        echo "cywdhd $f: $(cat /sys/module/cywdhd/parameters/$f 2>/dev/null || echo none)"
    done
    for f in /proc/[0-9]*/comm; do
        n=$(cat "$f" 2>/dev/null)
        case $n in
            dhd*|wl_*|*dhd*|*wlan*|*sdio*|*mmc*)
                p=${f#/proc/}
                p=${p%/comm}
                echo "thread $p $n $(chrt -p $p 2>&1 | tr '\n' ' ')"
                ;;
        esac
    done
}

rxb() {
    awk -F'[: ]+' '$2 == "wlan0" {print $3}' /proc/net/dev
}

p7() {
    local url=$1 a
    say "p7 wired audio"
    dhd
    [ -f "$D/a96.flac" ] || { echo "no $D/a96.flac"; return 0; }
    say "baseline 40 s, radio down"
    "$D/funeos-play" "$D/a96.flac" --vol 123 --seconds 40 > "$O/p7-base.out" 2>&1
    grep -E 'xruns|RATE|volume' "$O/p7-base.out" | tail -n 4
    conf
    up
    monstart A
    net wifi-2g.txt
    join 30 || return 0
    dhd
    say "play 110 s with 20 scans then 40 s of wget"
    "$D/funeos-play" "$D/a96.flac" --vol 123 --repeat one --seconds 110 > "$O/p7-wifi.out" 2>&1 &
    a=$!
    sleep 3
    i=0
    while [ $i -lt 20 ]; do
        scan > /dev/null
        i=$((i + 1))
    done
    say "20 scans done, $(grep -c CTRL-EVENT-SCAN-RESULTS "$O/$P-mon-A.raw") results"
    grep xruns "$O/p7-wifi.out" | tail -n 1
    if [ -n "$url" ]; then
        rx0=$(rxb)
        b=$(cs)
        wget -q -O /dev/null "$url" &
        w=$!
        sleep 40
        kill $w 2>/dev/null && echo "wget stopped after 40 s" || echo "wget ended in $(ms $b $(cs)) ms"
        echo "wlan0 rx $(($(rxb) - rx0)) bytes in $(ms $b $(cs)) ms"
    fi
    grep xruns "$O/p7-wifi.out" | tail -n 1
    wait $a
    grep -E 'xruns|RATE' "$O/p7-wifi.out" | tail -n 3
    top -b -n 1 | head -n 15
    "$D/funeos-play" "$D/a96.flac" --vol 0 --silent --seconds 1 > "$O/p7-vol0.out" 2>&1
    grep -E 'mixer' "$O/p7-vol0.out"
}

cap() {
    say "cap $1"
    export FUNEOS_WIFI_BSS=$1
    up
    echo "conf $(grep '^bss_max_count=' "$CONF")"
    monstart A
    sleep 3
    rss
    echo "before the scan: $($W walk | grep -E '^(walk|ERROR) ')"
    scan
    rss
    bsstable "$1"
    monstop
    grep -v 'CTRL-EVENT-BSS-' "$O/$P-mon-A.raw" > "$O/$P-mon-A.r"
    mv -f "$O/$P-mon-A.r" "$O/$P-mon-A.raw"
    $H down
    gone
}

p18() {
    local n caps=${*:-8 64 1000}
    for n in $caps; do
        case $n in
            '' | *[!0-9]*) say "p18: cap $n is not a number"; return 1 ;;
        esac
    done
    say "p18 one scan each at bss_max_count $caps"
    for n in $caps; do
        cap $n
    done
}

P=${1:-none}
shift
panic_set
ks=/tmp/funeos/funeos-kernel-state
[ -e "$ks" ] || [ "$(find /tmp/funeos-kernel-state -maxdepth 0 -type f -user 0 2> /dev/null)" != \
    /tmp/funeos-kernel-state ] || ks=/tmp/funeos-kernel-state
say "probe $P start, MemAvailable $(mem) kB, $(uname -v), $(tr '\n' ' ' 2>/dev/null < "$ks" || echo no kernel state)"
case $P in
    p1) guard 600 ;;
    p5) guard 400 ;;
    p7) guard 400 ;;
    p8) guard 240 ;;
    *) guard 120 ;;
esac
conf
case $P in
    p1|p3|p4|p6|p6u|p6nf|p7|p8|p9|p12|p15|p17|p5|p18) $P "$@" ;;
    *) echo "unknown probe $P" ;;
esac
finish 0
