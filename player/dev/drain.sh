#!/bin/sh
umask 077
me=$0
pidf=/tmp/funeos-drain.pid
logf=/tmp/funeos-drain.log
mixd=/data/funeos-drain
mix=amixer
[ -x /usr/bin/amixer ] || mix="ALSA_CONFIG_DIR=$mixd/alsa $mixd/bin/amixer"

prog='
function rd(f,   v) {
    v = "-"
    if ((getline v < f) <= 0)
        v = "-"
    close(f)
    return v
}
function num(v, d,   s) {
    if (v !~ /^-?[0-9]+$/)
        return "-"
    s = sprintf("%.0f", v / d)
    return s
}
function pct(d, t) {
    return t > 0 ? sprintf("%.1f", d * 100 / t) : "-"
}
function mounted(   l, f, ok) {
    ok = 0
    while ((getline l < (R "/proc/mounts")) > 0) {
        split(l, f, " ")
        if (f[2] == mnt)
            ok = 1
    }
    close(R "/proc/mounts")
    return ok
}
function put(line,   i, l, b, d, cmd) {
    if (out == "-") {
        print line
        fflush()
        return
    }
    held[nheld++] = line
    if (nheld > 2000) {
        for (i = 1; i < nheld; i++)
            held[i - 1] = held[i]
        nheld--
    }
    if (!mounted())
        return
    b = ""
    if ((getline l < out) <= 0)
        b = head "\n"
    close(out)
    for (i = 0; i < nheld; i++)
        b = b held[i] "\n"
    d = out
    sub(/\/[^\/]*$/, "", d)
    cmd = "grep -q \" " mnt " \" /proc/mounts && mkdir -p \"" d "\" && cat >> \"" out "\" 2>/dev/null"
    printf "%s", b | cmd
    if (close(cmd) == 0)
        nheld = 0
}
function procs(   i, p, l, j, q, c, f, t, s, g, top, best, k, m, have, seen) {
    have = ""
    s = 0
    for (k in now)
        delete now[k]
    for (i = 4; i <= NF; i++) {
        p = $i
        sub(/.*\//, "", p)
        f = $i "/stat"
        l = ""
        if ((getline l < f) <= 0) {
            close(f)
            continue
        }
        close(f)
        j = index(l, "(")
        q = 0
        while ((m = index(substr(l, q + 1), ")")) > 0)
            q += m
        if (!j || !q)
            continue
        c = substr(l, j + 1, q - j - 1)
        gsub(/[, ]/, "_", c)
        split(substr(l, q + 2), t, " ")
        now[p] = t[12] + t[13]
        name[p] = c
        if (t[3] == self)
            s += t[12] + t[13] + t[14] + t[15]
        if (c == "funeos")
            fdpid = p
        if (c ~ /^(funeos|bluetoothd|bluealsad|bluealsa|bt-agent|wpa_supplicant|udhcpc|hiby_player|sys_server|adbd)$/ && !((c) in seen)) {
            seen[c] = 1
            have = have == "" ? c : have " " c
        }
    }
    top = ""
    if (first) {
        for (k in dd)
            delete dd[k]
        for (k in now)
            if ((k in was) && wname[k] == name[k])
                dd[k] = now[k] - was[k]
            else
                dd[k] = now[k]
        for (m = 0; m < 3; m++) {
            best = ""
            for (k in dd)
                if (dd[k] > 0 && (best == "" || dd[k] > dd[best]))
                    best = k
            if (best == "")
                break
            top = (top == "" ? "" : top " ") name[best] ":" pct(dd[best], dtot)
            delete dd[best]
        }
        selfp = pct(s - sprev, dtot)
    }
    for (k in was)
        delete was[k]
    for (k in wname)
        delete wname[k]
    for (k in now) {
        was[k] = now[k]
        wname[k] = name[k]
    }
    sprev = s
    toplist = top == "" ? "-" : top
    proclist = have == "" ? "-" : have
}
function irqs(   l, f, n, c, k, r) {
    for (k in ic)
        delete ic[k]
    n = 0
    while ((getline l < (R "/proc/interrupts")) > 0) {
        if (++n == 1)
            continue
        split(l, f, " ")
        if (f[2] !~ /^[0-9]+$/)
            continue
        c = f[2] + 0
        ic["all"] += c
        if (l ~ /timer/)
            ic["tmr"] += c
        else if (l ~ /pdma/)
            ic["dma"] += c
        else if (l ~ /jzfb|lcdc/)
            ic["lcd"] += c
        else if (l ~ /bcmsdh/)
            ic["wifi"] += c
        else if (l ~ /mmc/)
            ic["mmc"] += c
        else if (l ~ /uart/)
            ic["uart"] += c
        else if (l ~ /otg/)
            ic["usb"] += c
        else if (l ~ /[iI]2[cC]/)
            ic["i2c"] += c
    }
    close(R "/proc/interrupts")
    r = "-"
    if (first && dt > 0) {
        r = ""
        split("tmr dma lcd wifi mmc uart usb i2c all", f, " ")
        for (n = 1; n <= 9; n++)
            r = (n > 1 ? r " " : "") f[n] ":" sprintf("%.0f", (ic[f[n]] - ip[f[n]]) / dt)
    }
    for (k in ip)
        delete ip[k]
    for (k in ic)
        ip[k] = ic[k]
    return r
}
function rfkill(   i, d, n, s, r) {
    r = ""
    for (i = 0; i < 32; i++) {
        d = R "/sys/class/rfkill/rfkill" i
        n = rd(d "/name")
        if (n == "-")
            continue
        s = rd(d "/state")
        r = (r == "" ? "" : r " ") n "=" s
    }
    return r == "" ? "-" : r
}
function pcm(   i, s, r, l, c, cmd) {
    r = ""
    for (i = 0; i < 2; i++) {
        s = rd(R "/proc/asound/card0/pcm" i "p/sub0/status")
        if (s == "-")
            continue
        sub(/^state: */, "", s)
        r = (r == "" ? "" : r " ") i ":" s
    }
    if (r != "")
        return r
    if (fdpid == "")
        return "-"
    cmd = "ls -l " R "/proc/" fdpid "/fd 2>/dev/null"
    c = 0
    while ((cmd | getline l) > 0)
        if (l ~ /pcmC[0-9]+D[0-9]+p/)
            c++
    close(cmd)
    return c ? "open" : "closed"
}
function mixer(n,   cmd, l, v) {
    if (R != "")
        return "-"
    cmd = mix " cget name=\"" n "\" 2>/dev/null"
    v = "-"
    while ((cmd | getline l) > 0)
        if (l ~ /^ *: values=/) {
            v = l
            sub(/^ *: values=/, "", v)
            gsub(/,/, " ", v)
        }
    close(cmd)
    return v
}
function state(   s) {
    s = rd(R data "/state.json")
    if (s ~ /"status":"playing"/)
        return "playing"
    if (s ~ /"status":"paused"/)
        return "paused"
    return "-"
}
function wifi(   r, m, i) {
    r = ""
    split("cywdhd brcmfmac", m, " ")
    for (i = 1; i <= 2; i++)
        if (rd(R "/sys/module/" m[i] "/initstate") != "-")
            r = (r == "" ? "" : r " ") m[i]
    return r == "" ? "-" : r
}
function cur(   v) {
    if (rd(R "/sys/class/axp/axp_reg") != "-")
        return "-"
    v = rd(R ps "/battery/current_now")
    if (v == "-")
        v = rd(R ps "/axp_battery/current_now")
    return num(v, 1000)
}
function temp(   v) {
    v = rd(R ps "/battery/temp")
    if (v == "-")
        v = rd(R ps "/axp_battery/temp")
    return v ~ /^-?[0-9]+$/ ? sprintf("%.1f", v / 10) : "-"
}
function soc(   v) {
    v = rd(R "/sys/class/thermal/thermal_zone0/temp")
    return v ~ /^-?[0-9]+$/ ? sprintf("%.1f", v / 1000) : "-"
}
function bl(   v) {
    v = rd(R "/sys/class/backlight/backlight_pwm0/brightness")
    if (v == "-")
        v = rd(R "/sys/class/backlight/pwm-backlight.0/brightness")
    return v
}
function udc(   v) {
    v = rd($3)
    return v
}
function memfree(   l, f, v) {
    v = "-"
    while ((getline l < (R "/proc/meminfo")) > 0)
        if (l ~ /^MemFree:/) {
            split(l, f, " ")
            v = f[2]
        }
    close(R "/proc/meminfo")
    return v
}
BEGIN {
    ps = "/sys/class/power_supply"
    head = "time,uptime_s,cap_pct,volt_mv,cur_ma,bat_status,ac_usb,bat_c,soc_c,cpu_mhz,cpu_busy_pct,cpu_io_pct,load,memfree_kb,top3_pct,self_pct,irq_per_s,backlight,pcm,port,vol,headset,wifi_mod,wlan0,rfkill,udc,procs,funeos"
    first = 0
    if (out == "-")
        print head
}
$1 == "T" {
    R = $2 == "-" ? "" : $2
    fdpid = ""
    split(rd(R "/proc/uptime"), u, " ")
    up = u[1]
    split(rd(R "/proc/stat"), c, " ")
    tot = 0
    for (i = 2; i <= 9; i++)
        tot += c[i]
    idle = c[5]
    io = c[6]
    dtot = first ? tot - ptot : 0
    dt = first ? up - pup : 0
    busy = first ? pct(dtot - (idle - pidle) - (io - pio), dtot) : "-"
    iop = first ? pct(io - pio, dtot) : "-"
    procs()
    ir = irqs()
    split(rd(R "/proc/loadavg"), la, " ")
    line = strftime("%Y-%m-%d %H:%M:%S") "," up "," rd(R ps "/battery/capacity") "," num(rd(R ps "/battery/voltage_now"), 1000) "," cur() "," rd(R ps "/battery/status") "," rd(R ps "/ac/online") " " rd(R ps "/usb/online") "," temp() "," soc() "," num(rd(R "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"), 1000) "," busy "," iop "," la[1] " " la[2] " " la[3] "," memfree() "," (first ? toplist : "-") "," (first ? selfp : "-") "," ir "," bl() "," pcm() "," mixer("Output Port Switch") "," mixer("Left Playback Volume") "," rd(R "/sys/class/switch/headset/state") "," wifi() "," rd(R "/sys/class/net/wlan0/operstate") "," rfkill() "," udc() "," proclist "," (fdpid == "" ? "-" : state())
    put(line)
    ptot = tot
    pidle = idle
    pio = io
    pup = up
    first = 1
}
'

feed() {
    for r in "$@"; do
        set -- "$r"/sys/class/udc/*/state
        u=$1
        set -- "$r"/proc/[0-9]*
        echo "T ${r:--} $u $*"
    done
}

card() {
    for m in /usr/data/mnt/sd_0 /mnt/sd_0; do
        grep -q " $m " /proc/mounts && { echo "$m"; return 0; }
    done
    return 1
}

alive() {
    p=$(cat "$pidf" 2>/dev/null)
    [ -n "$p" ] && [ -d "/proc/$p" ] && tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q "drain.sh run "
}

case $1 in
run)
    iv=$2
    out=$3
    echo $$ > "$pidf"
    trap 'rm -f "$pidf" "$me"' EXIT
    trap 'exit 0' TERM INT HUP
    while :; do
        feed ""
        sleep "$iv" || break
    done | awk -v mix="$mix" -v out="$out" -v mnt="${out%/funeos/drain/*}" -v self=$$ -v data="${FUNEOS_DATA_DIR:-/data/funeos}" "$prog"
    ;;
test)
    shift
    feed "$@" | awk -v mix="$mix" -v out=- -v self="${FUNEOS_DRAIN_SELF:-$$}" -v data=/data/funeos "$prog"
    ;;
start)
    iv=${2:-60}
    case $iv in ''|*[!0-9]*|0) echo "drain.sh: bad interval '$iv'" >&2; exit 2 ;; esac
    alive && { echo "drain.sh: already running, pid $(cat "$pidf")" >&2; exit 1; }
    m=$(card) || { echo "drain.sh: no card mounted" >&2; exit 1; }
    mkdir -p "$m/funeos/drain" || exit 1
    out=$m/funeos/drain/$(date +%Y%m%d-%H%M%S).csv
    cd / && sh -c "nohup setsid sh $me run $iv $out > $logf 2>&1 < /dev/null &"
    i=0
    while ! alive && [ $i -lt 30 ]; do
        usleep 100000
        i=$((i + 1))
    done
    alive || { echo "drain.sh: did not start: $(cat $logf 2>/dev/null)" >&2; exit 1; }
    echo "drain.sh: pid $(cat "$pidf"), every $iv s, $out"
    ;;
stop)
    alive || { rm -f "$pidf"; echo "drain.sh: not running"; exit 0; }
    p=$(cat "$pidf")
    kill -TERM -"$p" 2>/dev/null
    i=0
    while [ -d "/proc/$p" ] && [ $i -lt 20 ]; do
        usleep 100000
        i=$((i + 1))
    done
    [ -d "/proc/$p" ] && kill -KILL -"$p" 2>/dev/null
    rm -f "$pidf"
    echo "drain.sh: stopped $p"
    ;;
status)
    if alive; then
        echo "running pid $(cat "$pidf") $(tr '\0' ' ' < /proc/$(cat "$pidf")/cmdline)"
    else
        echo "not running"
    fi
    m=$(card) || { echo "no card mounted"; exit 0; }
    for f in "$m"/funeos/drain/*.csv; do
        [ -f "$f" ] && echo "$f $(wc -l < "$f") lines"
    done
    [ -f "$f" ] && tail -n 1 "$f"
    [ -s "$logf" ] && tail -n 3 "$logf"
    exit 0
    ;;
dir)
    m=$(card) || exit 1
    echo "$m/funeos/drain"
    ;;
*)
    echo "usage: drain.sh start [interval] | stop | status | dir | run interval csv | test root..." >&2
    exit 2
    ;;
esac
