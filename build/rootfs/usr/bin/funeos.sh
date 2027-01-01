#!/bin/sh

r=${FUNEOS_ROOT:-}
pr=${FUNEOS_PROC:-/proc}
sp=${FUNEOS_SVC_PROC:-$pr}
t=$r/tmp/funeos
lock=$t/funeos.launcher.lock
tick=$t/funeos.tick
log=$t/funeos.log
boot=$t/funeos-boot
late_s=30
glp=$t/funeos-gl.pid
dlmp=$t/funeos-dlm.pid
crashes=$t/funeos.crashes
hmax=226304
memx=$t/funeos.memexits

data_paths() {
    d=$1
    runs=$d/runs
    gls=$d/glstuck
    glb=$d/glstuck.boot
    cnb=$d/crashnet.boot
    holdf=$d/dev/holdreboot
    net=$d/crashnet
}

data_paths "$r/data/funeos"
g=$r/sys/class/android_usb/android0
k=$r/sys/kernel/config/usb_gadget/adb_demo
sd=$r/usr/data/mnt/sd_0
pm=$r/dev/pmsg0
board=$(cat "$r/etc/funeos/board" 2>/dev/null)
bl=$r/sys/class/backlight/backlight_pwm0/brightness
blv=35
bcd=
kick=1
cfs=1
lun=
uacfn=
as=$r/etc/init.d/adb/S440adb
inq=$k/functions/mass_storage.0/inquiry_string
case $board in
    v1) fam=x1600 kick=0 uacfn=uac_sa.a lun=$k/functions/mass_storage.0/lun.0/file ;;
    r1) fam=x1600 kick=0 uacfn=uac_sa.a lun=$k/functions/mass_storage.0/lun.0/file ;;
    a105)
        fam=a105 kick=0 uacfn=uac2.a k=$r/sys/kernel/config/usb_gadget/funeos
        as=$r/etc/init.d/S05adb inq=$k/functions/mass_storage.0/lun.0/inquiry_string
        lun=$k/functions/mass_storage.0/lun.0/file
        bl=$r/sys/class/backlight/backlight/brightness blv=89
        ;;
    dx160)
        fam=dx160 kick=0 k=$r/sys/kernel/config/usb_gadget/funeos
        as=$r/etc/init.d/S05adb inq=$k/functions/mass_storage.0/lun.0/inquiry_string
        lun=$k/functions/mass_storage.0/lun.0/file
        bl=$r/sys/class/backlight/backlight/brightness blv=50
        ;;
    m500)
        fam=m500 kick=0 k=$r/sys/kernel/config/usb_gadget/m500 sd=$r/mnt/sd_0
        inq=$k/functions/mass_storage.0/lun.0/inquiry_string
        lun=$k/functions/mass_storage.0/lun.0/file
        bl=$r/sys/class/backlight/panel0-backlight/brightness blv=128
        ;;
    r4)
        fam=r4 k=$r/sys/kernel/config/usb_gadget/funeos sd=$r/mnt/sd_0
        as=$r/etc/init.d/S05adb inq=$k/functions/mass_storage.0/lun.0/inquiry_string
        bl=$r/sys/class/backlight/panel0-backlight/brightness blv=102
        ;;
    a30 | a40 | a50)
        fam=mt8590 lun=$g/f_mass_storage/lun/file as=$r/usr/libexec/funeos-adb
        case $board in a30) bcd=0102 ;; a40) bcd=0105 ;; a50) bcd=0104 ;; esac
        bl=$r/sys/class/leds/lcd-backlight/brightness blv=89
        ;;
    ap80)
        fam=ap80 as=$r/usr/libexec/funeos-adb
        case $(uname -r) in
            3.10.*) cfs=0 lun=$g/f_mass_storage/lun/file ;;
            *)
                kick=0 uacfn=uac_sa.a k=$r/sys/kernel/config/usb_gadget/funeos
                inq=$k/functions/mass_storage.0/inquiry_string lun=$k/functions/mass_storage.0/lun.0/file
                ;;
        esac
        bl=$r/sys/class/backlight/pwm-backlight.0/brightness blv=140
        ;;
    *) fam=none ;;
esac
dname="fune ${board:-noboard}"
amode=normal
if [ $fam = a105 ]; then
    amode=
    read -r amode 2> /dev/null < "$t/funeos.mode"
    [ -n "$amode" ] || amode=setup
fi
wd=$r/dev/watchdog
wdn=0
asd=$sd
rnames="$board.upt update.upt"
usame=
upok=
[ $fam = x1600 ] || asd=$r/mnt/sd_0
. "$r/usr/libexec/funeos-bounded.sh"
card_host "$board"
build=
if [ $fam != none ]; then
    if [ $fam != dx160 ]; then
        read -r build 2> /dev/null < "$r/etc/funeos/build"
    fi
    case $build in *[!0-9a-f]*) build= ;; esac
    if [ ${#build} != 32 ]; then
        build=$(md5sum 2>/dev/null < "$r/usr/bin/funeos")
        build=${build%% *}
    fi
fi
gpd=
gpt=
gpr=
read -r gpd gpt 2> /dev/null < "$r/etc/funeos/gpufloor"
case $gpd in /sys/class/devfreq/*/* | /sys/class/devfreq/.*) gpd= ;; /sys/class/devfreq/?*) ;; *) gpd= ;; esac
case $gpt in ''|*[!0-9]*) gpd= ;; esac
drn=
read -r drn 2> /dev/null < "$r/etc/funeos/darkrest"
case $drn in /sys/class/devfreq/*/* | /sys/class/devfreq/.*) drn= ;; /sys/class/devfreq/?*) ;; *) drn= ;; esac
child=
devsaid=0
dok=1
nmem=
dset=
adbk=
pendsaid=0
holdsaid=
holdbad=
hung=0
cnt= cpid=
tainted_seen=0
stucksaid=
kt=0 ktl=0 kto= ktu= ktm= ktp= ktd=0 ktn=-10
kts=$r/usr/lib/funeos/ktext.sum
ktc=$r/sys/class/power_supply/usb/online
[ $fam = x1600 ] && [ -x "$r/usr/bin/funeos-ktext" ] && [ -f "$kts" ] && kt=1
bleft=
rfix= rfixd= rfixv=
clist=
ckeep=
cpend=
crecn=0
cleft=
tstuck=
tailp=
asked=0
refilled=0
seen_h=0
seen_s=0
fifo=0
checked=0
killed=0
orphan=0
rtk=0
crec=0
gate_v=
gate_own=
dstat=
dkill=0
ms=
mw=
hbs=
st=0
kept=
ktwin=
dlm=
cnm=
rbin=$r/usr/bin/funeos-rescue
rmode=0
resc=
rwhy= gwhy=
dwhy=
hent= hcls= hver= hseq= hsize= hmt= hbld= himg= hkg= hneed= hq= hb= rq=
pbin= pver= pline= pst=
rums=0
rlogo=0
rcrash=0
rbusy=
cown=
cmark=
csrc=
cvol=
cnum=
rtook=0
rran=0
safe1=0
webkeep=0
mkeep=0
mpid=
dmarkfail=0
pmf=0
klon=0

say() {
    local up x
    read up x < /proc/uptime
    echo "$up funeos.sh[$$]: $*" >> "$log"
    [ ! -e "$pm" ] || echo "$up funeos.sh[$$]: $*" 2> /dev/null >> "$pm"
}

num() {
    local v= x=
    [ -r "$1" ] && read -r v x < "$1"
    [ -z "$build" ] || { [ "$1" != "$runs" ] && [ "$1" != "$gls" ]; } || [ "$x" = "$build" ] || v=0
    case $v in
        ''|*[!0-9]*|0?*) v=0 ;;
        ??????????*) v=999999999 ;;
    esac
    echo "$v"
}

tell() {
    say "$*"
    echo "funeos.sh[$$]: $*" 2> /dev/null >> "$r/dev/kmsg"
}

rec() {
    local up x
    read up x < /proc/uptime
    echo "$up $*" >> "$boot"
}

new600() {
    rm -f "$1" && (umask 077 && echo "$2" > "$1")
}

put() {
    case $1 in
        "$d"/*) new600 "$1.$$.tmp" "$2" ;;
        *) echo "$2" > "$1.$$.tmp" ;;
    esac && mv -f "$1.$$.tmp" "$1" && return 0
    rm -f "$1.$$.tmp"
    return 1
}

pm_ship() {
    local l i=0 old=0
    [ $fam = m500 ] && [ -c "$pm" ] || return 0
    if [ "$1" = new ]; then
        pmf=0
        [ -r "$log" ] && command exec 4< "$log" && pmf=1 && cat <&4 > /dev/null
        return 0
    fi
    [ $pmf = 1 ] || return 0
    [ "$log" -ef "/proc/$$/fd/4" ] || old=1
    while [ $i -lt 200 ]; do
        l=
        IFS= read -r l <&4 || [ -n "$l" ] || break
        case $l in
            *" funeos.sh[$$]: "*) ;;
            *) printf '%s\n' "$l" ;;
        esac
        i=$((i + 1))
    done 2> /dev/null >> "$pm"
    if [ $old = 1 ] && [ $i -lt 200 ]; then
        pmf=0
        [ -r "$log" ] && command exec 4< "$log" && pmf=1
    fi
    return 0
}

klog_on() {
    local k=$d/kcrash
    [ $fam = m500 ] || return 0
    if [ ! -e "$d/dev/log" ]; then
        klon=0
        return 0
    fi
    [ $klon = 0 ] || return 0
    klon=1
    if [ -L "$k" ] || ! mkdir -p "$k" || ! chmod 700 "$k"; then
        say "kernel log not kept: no $k"
        return 0
    fi
    ( setsid -- "$r/usr/bin/funeos-m500vendor" klog "$k" "$d/dev/log" "$t/funeos-klog.lock" \
        < /dev/null >> "$log" 2>&1 3>&- 4>&- & )
}

dead_mark() {
    put "$t/funeos.deadend" "$1 $2" && return 0
    [ $dmarkfail = 1 ] || tell "dead end mark $1 $2 not written"
    dmarkfail=1
}

vol_reopen() {
    rm -f "$d/fatcheck.vol.$$.tmp" && (umask 077 && sed "$1" "$d/fatcheck.vol" > "$d/fatcheck.vol.$$.tmp") && sync &&
        mv -f "$d/fatcheck.vol.$$.tmp" "$d/fatcheck.vol" && sync && return 0
    rm -f "$d/fatcheck.vol.$$.tmp"
    return 1
}

nolog() {
    local l=$log
    log=/dev/null
    tell "log $l not writable, no log"
}

down_sync() {
    if [ $fam = a105 ]; then sync; else "$r/usr/bin/funeos-syncfs" "$r/data"; fi
}

down_mark() {
    local b
    [ $fam = a105 ] || [ $fam = x1600 ] || [ $fam = ap80 ] || return 0
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id" || return 0
    new600 "$d/shutdown.id.$$.tmp" "$b" && down_sync && mv -f "$d/shutdown.id.$$.tmp" "$d/shutdown.id" && down_sync && return 0
    rm -f "$d/shutdown.id.$$.tmp"
    return 1
}

slept_last() {
    [ -f "$d/rested" ] && [ -r "$d/sleep.log" ] || return 1
    sl=
    while read -r _ sk _; do
        case $sk in enter | wake | abort) sl=$sk ;; esac
    done < "$d/sleep.log"
    [ "$sl" = enter ]
}

put_n() {
    nmem=$1
    [ $dok = 1 ] || return 1
    [ "$1" != 0 ] || rm -f "$d/rested"
    if { [ "$(num "$runs")" = "$1" ] && [ -e "$runs" ]; } ||
        { new600 "$runs.$$.tmp" "$1${build:+ $build}" && sync && mv -f "$runs.$$.tmp" "$runs" && sync; }; then
        nmem=
        return 0
    fi
    rm -f "$runs.$$.tmp"
    return 1
}

gl_fam() {
    [ $fam = dx160 ] || [ $fam = mt8590 ] || [ $fam = m500 ]
}

gl_there() {
    local n v x
    [ "$(pstart "$1" z)" = "$2" ] || return 1
    if [ -z "$(pstart "$1")" ]; then
        set -- "$1" "$2" "$3" "/proc/$1/task"/*
        [ $# -gt 4 ] || return 1
    fi
    v=
    while read -r n v x; do
        [ "$n" = Uid: ] && break
        v=
    done 2> /dev/null < "/proc/$1/status"
    [ "$v" = "$3" ]
}

gl_count() {
    local k h=$hung
    k=$(($(num "$gls") + 1))
    if ! { new600 "$gls.$$.tmp" "$k${build:+ $build}" && bounded_for 5 "$r/usr/bin/funeos-syncfs" "$r/data" &&
        mv -f "$gls.$$.tmp" "$gls" && bounded_for 5 "$r/usr/bin/funeos-syncfs" "$r/data"; }; then
        rm -f "$gls.$$.tmp"
        hung=$h
        tell "$1, stuck count $k not written to $gls"
        crash_dead "gl stuck count not written" "crash record not saved"
    fi
    hung=$h
    say "$1, stuck count $k"
}

gl_stuck() {
    local p= s= u= ms= x i=0
    gl_fam && [ -f "$glp" ] || return 1
    read -r p s u ms x 2> /dev/null < "$glp"
    rm -f "$glp"
    for x in "$p" "$s" "$u" "$ms"; do
        case $x in ''|*[!0-9]*) say "gl helper mark $glp unreadable"; return 1 ;; esac
    done
    while gl_there "$p" "$s" "$u" && [ $i -lt $(((ms + 999) / 1000)) ]; do
        sleep 1
        i=$((i + 1))
    done
    gl_there "$p" "$s" "$u" || return 1
    if [ $fam = dx160 ] && [ -e "$t/funeos.poweroff" ]; then
        say "gl helper $p still there $ms ms after the player, at a power off"
        return 0
    fi
    gl_count "gl helper $p still there $ms ms after the player"
    return 0
}

gl_keep() {
    local k=$d/kcrash f= x n=1 b= up
    [ ! -L "$k" ] && mkdir -p "$k" && chmod 700 "$k" || return 1
    for x in "$k"/gl[0-9][0-9][0-9][0-9][0-9][0-9]; do
        [ -f "$x" ] && f=$x
    done
    [ -z "$f" ] || n=$((1${f##*/gl} - 999999))
    f=$k/gl$(printf '%06d' $n)
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    read -r up x < /proc/uptime
    rm -f "$k/gl.tmp"
    if (
        umask 077
        {
            echo "$1 at $(date +%s) up $up boot ${b:-none} build ${build:-none} stuck count $(num "$gls")"
            echo "battery $(tail -n 1 "$d/battery.log" 2> /dev/null)"
            cat "$log.1" "$log" 2> /dev/null | tail -c 131072
            [ ! -f "$t/funeos-gl.log" ] || tail -c 32768 "$t/funeos-gl.log" | sed 's/^/gl /'
            "$r/bin/dmesg" < /dev/null 2> /dev/null | tail -c 65536 | sed 's/^/kernel /'
            echo end
        } > "$k/gl.tmp"
    ) && mv -f "$k/gl.tmp" "$f"; then
        set -- "$k"/gl[0-9][0-9][0-9][0-9][0-9][0-9]
        while [ $# -gt 5 ]; do
            rm -f "$1"
            shift
        done
        return 0
    fi
    rm -f "$k/gl.tmp"
    return 1
}

gl_restart() {
    local k w="graphics stopped" s= h=$hung y=${1:-gl helper stuck}
    case $fam in
        mt8590)
            k=$(num "$gls")
            if [ "$k" -ge 2 ]; then
                if ! boot_mark "$glb"; then
                    tell "gl helper stuck $k times, boot mark not written to $glb"
                    crash_dead "gl stuck boot mark not written" "crash record not saved"
                fi
                w="graphics stopped twice" s=" $k times"
            fi
            [ -e "$lock/stop" ] && quit "exit $status, $y$s, stopped"
            say "exit $status, $y$s, power off"
            rm -rf "$lock"
            dead_mark poweroff gl
            mt_off "$w"
            exit 0
            ;;
        dx160 | m500)
            tell "$y, syncfs and sysrq restart"
            [ $fam != m500 ] || bounded_for 10 gl_keep "$y" || say "gl record not written to $d/kcrash"
            bounded_for 5 "$r/usr/bin/funeos-syncfs" "$r/data"
            hung=$h
            card_close 5 glrestart
            hung=$h
            charge_on "graphics restart"
            [ -w "$r/proc/sysrq-trigger" ] && echo b 2> /dev/null > "$r/proc/sysrq-trigger"
            say "sysrq restart not taken, the crash net goes on"
            ;;
        *) say "no gl restart for $fam, the crash net goes on" ;;
    esac
}

gl_off() {
    local i=0
    bounded_for 5 off_keep || say "power off mark not written"
    bounded "$r/usr/bin/funeos-syncfs" "$r/data"
    tell "gl helper stuck, power off without init"
    "$r/sbin/poweroff" -n -f < /dev/null >> "$log" 2>&1 3>&- &
    while [ $i -lt 10 ]; do
        sleep 1
        i=$((i + 1))
    done
    tell "power off not done after 10 s, sysrq restart"
    [ -w "$r/proc/sysrq-trigger" ] && echo b 2> /dev/null > "$r/proc/sysrq-trigger"
    say "sysrq restart not taken"
}

boot_mark() {
    local b= h=$hung
    rm -f "$1"
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    if [ -n "$b" ] && new600 "$1.$$.tmp" "$b" && bounded_for 5 "$r/usr/bin/funeos-syncfs" "$r/data" &&
        mv -f "$1.$$.tmp" "$1" && bounded_for 5 "$r/usr/bin/funeos-syncfs" "$r/data"; then
        hung=$h
        return 0
    fi
    rm -f "$1.$$.tmp"
    hung=$h
    return 1
}

cycled() {
    local a= b=
    read -r a 2> /dev/null < "$1"
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    [ -n "$a" ] && [ -n "$b" ] && [ "$a" != "$b" ]
}

alive() {
    local a b s x
    [ -n "$1" ] && [ -r "/proc/$1/stat" ] || return 1
    read -r a b s x 2> /dev/null < "/proc/$1/stat" || return 1
    [ "$s" != Z ] || return 1
    case $(tr '\0' ' ' 2> /dev/null < "/proc/$1/cmdline") in
        *funeos*) return 0 ;;
    esac
    return 1
}

pstart() {
    local s z=${2:-}
    s=$(cat "/proc/$1/stat" 2> /dev/null) || return 0
    s=${s##*\)}
    set -f
    set -- $s
    set +f
    [ "$1" = Z ] && [ -z "$z" ] || echo "${20}"
    return 0
}

alive_child() {
    local a b s p x
    [ -n "$1" ] && [ -r "/proc/$1/stat" ] || return 1
    read -r a b s p x 2> /dev/null < "/proc/$1/stat" || return 1
    [ "$s" != Z ] && [ "$p" = $$ ] || return 1
    [ $checked = 0 ] || return 0
    checked=1
    case $(tr '\0' ' ' 2> /dev/null < "$pr/$1/cmdline") in
        ''|*funeos*) return 0 ;;
    esac
    return 1
}

main_task() {
    local a b x
    ms=
    mw=
    read -r a b ms x 2> /dev/null < "$pr/$child/task/$child/stat" || return 1
    read -r mw 2> /dev/null < "$pr/$child/task/$child/wchan"
    return 0
}

hsay() {
    say "$*"
    echo "$*" >> "$t/funeos.hang"
}

hput() {
    local m=0
    [ -f "$d/hang.log" ] && m=$(wc -c < "$d/hang.log")
    if [ "${m:-0}" -ge $hmax ]; then
        cat > /dev/null
        return 0
    fi
    (umask 077 && cut -b 1-1024 | head -c $((hmax - m)) >> "$d/hang.log")
    chmod 600 "$d/hang.log" 2> /dev/null
}

task_dump() {
    local x a b s y w l
    for x in "$1/task/"*; do
        read -r a b s y 2> /dev/null < "$x/stat" || continue
        w=
        read -r w 2> /dev/null < "$x/wchan"
        hsay "hang task ${x##*/} $b $s ${w:-?}"
        [ "$s" = D ] && n=$((n + 1))
        [ -r "$x/stack" ] || continue
        while read -r l; do
            hsay "hang stack ${x##*/} $l"
        done 2> /dev/null < "$x/stack"
    done
}

hang_dump() {
    local p a b s pp y n=0
    [ -e "$d/hang.log" ] && mv -f "$d/hang.log" "$d/hang.log.1"
    tail -n 200 "$log" > "$t/funeos.hang" 2> /dev/null
    task_dump "$pr/$child"
    for p in "$pr"/[0-9]*; do
        read -r a b s pp y 2> /dev/null < "$p/stat" || continue
        [ "$pp" = "$child" ] && [ "$b" = "(funeos-gl)" ] && task_dump "$p"
    done
    hsay "hang d_tasks $n"
    hput < "$t/funeos.hang"
    rm -f "$t/funeos.hang"
    crash_seen
}

hang_ask() {
    local i=0 a b s y
    "$r/bin/kill" -ABRT "$child"
    while [ $i -lt 15 ] && read -r a b s y 2> /dev/null < "$pr/$child/stat" && [ "$s" != Z ]; do
        sleep 0.2
        i=$((i + 1))
    done
}

hexok() {
    case $1 in
        0x*) case ${1#0x} in '' | *[!0-9a-f]*) return 1 ;; esac ;;
        *) return 1 ;;
    esac
    return 0
}

log_cut() {
    local c=$1 k=1
    shift
    if [ $(($(cat "$@" 2> /dev/null | wc -c))) -gt $c ] &&
        [ $(($(cat "$@" 2> /dev/null | tail -c $c | wc -l))) -gt 1 ]; then
        k=2
    fi
    cat "$@" 2> /dev/null | tail -c $c | tail -n +$k
}

log_keep() {
    local k=$d/funeos.log.kept
    [ "$log" != /dev/null ] || return 0
    if ( umask 077 && log_cut 262144 "$log.1" "$log" > "$k.$$.tmp" ) && mv -f "$k.$$.tmp" "$k"; then
        if data_sync; then
            rm -f "$d/funeos.log.kept.tail" "$d/funeos.log.kept.tail.1"
        fi
        return 0
    fi
    rm -f "$k.$$.tmp"
    say "funeos.log not kept in $d"
    return 1
}

data_sync() {
    local rc=0 h=$hung
    bounded_for 5 "$r/usr/bin/funeos-syncfs" "$d" || rc=1
    hung=$h
    return $rc
}

hang_tail() {
    local k=$d/funeos.log.kept.tail n=0 u x
    umask 077
    read -r u x < /proc/uptime
    [ ! -f "$k" ] || n=$(wc -c < "$k")
    [ $((n)) -lt 65536 ] || mv -f "$k" "$k.1"
    {
        echo "tail $(date +%s) up ${u%.*} no heartbeat"
        log_cut 16384 "$log.1" "$log"
    } >> "$k" && "$r/usr/bin/funeos-syncfs" "$d"
}

hang_near() {
    local h=$hung
    [ $rmode = 0 ] && [ "$log" != /dev/null ] || return 0
    [ ! -e "$t/funeos.poweroff" ] && [ ! -e "$t/funeos.recovery" ] && [ ! -e "$t/funeos.reboot" ] || return 0
    [ -z "$tailp" ] || ! kill -0 "$tailp" 2> /dev/null || return 0
    bounded_for 5 hang_tail || say "log tail not written in $d"
    tailp=$bleft
    hung=$h
}

log_lost() {
    local k=$d/funeos.log.kept.tail o=$d/funeos.log.kept.lost
    [ -f "$k" ] || [ -f "$k.1" ] || return 0
    if ( umask 077 && log_cut 131072 "$k.1" "$k" > "$o.$$.tmp" ) &&
        { [ ! -f "$o" ] || mv -f "$o" "$o.1"; } && mv -f "$o.$$.tmp" "$o" && data_sync; then
        rm -f "$k" "$k.1"
        say "the last run had no end, its log is in $o"
        return 0
    fi
    rm -f "$o.$$.tmp"
    say "$k not moved to $o"
    return 1
}

logs_age() {
    local n=
    [ -f "$d/logs.want" ] || return 0
    read -r n 2> /dev/null < "$d/logs.want"
    if [ "$n" = 0 ]; then
        put "$d/logs.want" 1
    else
        rm -f "$d/logs.want"
        say "logs asked for are replaced by newer ones, no copy"
    fi
}

log_turn() {
    [ -f "$d/funeos.log.kept" ] || return 0
    mv -f "$d/funeos.log.kept" "$d/funeos.log.kept.1" && return 0
    say "funeos.log.kept not moved to funeos.log.kept.1"
    return 1
}

crash_take() {
    local f=$d/crash.rec l=$d/crash.log tmp=$t/crash.take kind=exit up x m hdr pl=0 s= p= a b z tok=0 ge=
    local none="no player record" bf=$r/etc/funeos/build
    crec=0
    [ -L "$f" ] && f=
    [ "$1" = 3 ] && [ -e "$t/funeos.memgate.exit" ] && none="memory gate"
    if [ "$1" = left ] || [ "$1" = 0 ]; then
        [ -n "$f" ] && [ -s "$f" ] || return 0
    fi
    m=$(wc -c 2> /dev/null < "$l")
    [ "${m:-0}" -gt 65536 ] && mv -f "$l" "$l.1"
    read -r up x < /proc/uptime
    if [ "$1" = left ]; then
        hdr="exit left at $(date +%s) up $up"
    else
        if [ $killed = 1 ]; then
            kind=hang
        elif [ "$1" = 137 ] && { [ -e "$lock/stop" ] || [ -e "$lock/down" ]; }; then
            kind=stopkill
        fi
        [ $rmode = 0 ] || kind=rescue
        case $1 in 132 | 135 | 138 | 139) bf= ;; esac
        if [ "$bin" = "$r/usr/bin/funeos" ] && [ ${#build} = 32 ] && [ -n "$bf" ] && [ -f "$bf" ] &&
            ! [ "$bin" -nt "$bf" ] && ! [ "$bin" -ot "$bf" ]; then
            m=$build
        else
            m=$(md5sum 2> /dev/null < "$bin")
        fi
        hdr="$kind $1 at $(date +%s) up $up bin $bin md5 ${m%% *} n $2 c $3"
    fi
    true > "$tmp" && chmod 600 "$tmp" && tok=1
    [ -e "$l" ] || { true > "$l"; chmod 600 "$l"; }
    [ -n "$f" ] && [ -s "$f" ] && head -c 16384 "$f" > "$tmp" 2> /dev/null
    {
        echo "$hdr"
        if [ -s "$tmp" ]; then
            while IFS= read -r a || [ -n "$a" ]; do
                printf '%s\n' "$a"
            done < "$tmp"
        else
            echo "$none"
        fi
        if [ "$1" != left ] && [ "$1" -gt 128 ]; then
            "$r/bin/dmesg" < /dev/null 2> /dev/null | tail -n 40 | sed 's/^/kernel /'
        fi
    } >> "$l" || tok=0
    chmod 600 "$l" 2> /dev/null
    if [ -s "$tmp" ]; then
        crec=1
        while read -r a b z; do
            case "$a $b $z" in
                "crash 1 funeos") pl=1 s= p= ;;
                "crash 1 "*) pl=0 ;;
                "gl end"*) ge="$a $b $z" ;;
            esac
            [ $pl = 1 ] || continue
            case $a in
                sig) s=$b ;;
                pc) p=$b ;;
            esac
        done < "$tmp"
    fi
    if hexok "$s"; then
        hexok "$p" || p=none
        say "exit $1, crash record sig $s pc $p in crash.log"
    elif gl_fam && [ -n "$ge" ]; then
        say "exit $1, $ge in crash.log"
    else
        say "exit $1, $none in crash.log"
    fi
    [ $tok = 1 ] && [ -n "$f" ] && [ -f "$f" ] && true > "$f"
    rm -f "$tmp"
    [ "$1" = left ] || crash_seen
}

group() {
    local x a b s y
    for x in "$pr/${1:-$child}/task/"*; do
        read -r a b s y 2> /dev/null < "$x/stat" || continue
        [ "$s" = Z ] || return 0
    done
    return 1
}

group_states() {
    local x a b s y w out=
    for x in "$pr/$child/task/"*; do
        read -r a b s y 2> /dev/null < "$x/stat" || continue
        w=
        read -r w 2> /dev/null < "$x/wchan"
        out="$out ${x##*/} $s ${w:-?}"
    done
    echo "$out"
}

d_wchan() {
    local x a b s y w out=
    for x in "$pr/$child/task/"*; do
        read -r a b s y 2> /dev/null < "$x/stat" || continue
        [ "$s" = D ] || continue
        w=
        read -r w 2> /dev/null < "$x/wchan"
        out="$out ${x##*/}:${w:-?}"
    done
    echo "$out"
}

kill_pending() {
    local x l v
    for x in "$pr/$child/task/"*; do
        while read -r l v; do
            case $l in
                SigPnd:|ShdPnd:)
                    v=${v%??}
                    case ${v#"${v%?}"} in [13579bdfBDF]) return 0 ;; esac
                    ;;
            esac
        done 2> /dev/null < "$x/status"
    done
    return 1
}

crash_seen() {
    local l=
    read -r l 2> /dev/null < "$runs"
    put "$d/crash.seen" "$l"
}

crash_sign() {
    local a b k= s= l= x=
    [ $crec = 1 ] && return 0
    read -r s 2> /dev/null < "$d/crash.seen"
    read -r l 2> /dev/null < "$runs"
    [ -n "$s" ] && [ "$s" = "$l" ] && return 0
    while read -r a b; do
        case $a in
            kind) k=$b ;;
            record) x=$b ;;
        esac
    done 2> /dev/null < "$t/funeos-pstore-state"
    case $k in
        panic | lockup | oops | wdt | dreboot) return 0 ;;
        unknown) [ -n "$x" ] && [ "$x" != none ] && return 0 ;;
    esac
    return 1
}

pmu_read() {
    local l= v
    echo "$1" 2> /dev/null > "$axp" || return 1
    read -r l 2> /dev/null < "$axp"
    v=${l#"REG[0x$1]=0x"}
    [ "$v" != "$l" ] || return 1
    case $v in
        [0-9a-fA-F]) echo "0$v" ;;
        [0-9a-fA-F][0-9a-fA-F]) echo "$v" ;;
        *) return 1 ;;
    esac
}

pmu_boot() {
    local axp=$r/sys/class/axp/axp_reg a b k= x= v
    [ -e "$axp" ] || return 0
    a=$(pmu_read 20)
    b=$(pmu_read 21)
    echo 00 2> /dev/null > "$axp"
    while read -r x v; do
        [ "$x" = kind ] && k=$v
    done 2> /dev/null < "$t/funeos-pstore-state"
    if [ -n "$a" ] && [ -n "$b" ]; then
        tell "pmu on 0x$a off 0x$b kind ${k:-none}"
    else
        tell "pmu on/off source not read (on ${a:-none} off ${b:-none})"
    fi
}

wdt_pid() {
    local p
    p=$(cat "$t/funeos-wdt.pid" 2> /dev/null)
    [ -n "$p" ] || return 1
    [ "$(cat "/proc/$p/comm" 2> /dev/null)" = funeos-wdt ] || return 1
    echo "$p"
}

wdt_stop() {
    local p a b s x i=0
    p=$(wdt_pid) || return 0
    kill -TERM "$p" 2> /dev/null
    while [ $i -lt 20 ] && read -r a b s x 2> /dev/null < "/proc/$p/stat" && [ "$s" != Z ]; do
        sleep 0.1
        i=$((i + 1))
    done
}

reboot_hold_ok() {
    local id x cur
    hold_last=0
    hold_now=$(date +%s 2> /dev/null)
    read -r hold_last id x 2> /dev/null < "$1"
    case $hold_last in ''|*[!0-9]*|0?*|???????????*) hold_last=0 ;; esac
    [ -n "$hold_now" ] || return 1
    if [ $hold_last -gt $hold_now ]; then
        cur=
        read -r cur 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
        [ -n "$cur" ] && [ "$id" = "$cur" ] && return 0
        put "$1" "$hold_now held" || say "${1##*/} stamp not rewritten"
        return 1
    fi
    [ $((hold_now - hold_last)) -ge 1800 ]
}

reboot_held() {
    if [ "$fam" != x1600 ] || { [ ! -e "$holdf" ] && [ ! -L "$holdf" ]; }; then
        holdsaid=
        holdbad=
        return 1
    fi
    if [ "$(find "$d" "$d/dev" -maxdepth 0 -type d -user "$(id -u)" ! -perm /022 2> /dev/null)" != "$d
$d/dev" ]; then
        holdwhy="$d or $d/dev not a dir of uid $(id -u) without group or other write"
    elif [ ! -f "$holdf" ] || [ -L "$holdf" ] ||
        [ "$(find "$holdf" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" != "$holdf" ]; then
        holdwhy="not a regular file owned by uid $(id -u)"
    else
        holdid=
        holdboot=
        read -r holdid 2> /dev/null < "$holdf"
        read -r holdboot 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
        if [ -z "$holdboot" ]; then
            holdwhy="boot id unread"
        elif [ "$holdid" != "$holdboot" ]; then
            holdwhy="first line not this boot's id"
        else
            holdbad=
            return 0
        fi
    fi
    holdsaid=
    [ "$holdbad" = "$holdwhy" ] || say "dev/holdreboot refused, $holdwhy"
    holdbad=$holdwhy
    return 1
}

hold_say() {
    case " $holdsaid " in *" $1 "*) return 0 ;; esac
    holdsaid="$holdsaid $1"
    say "$2"
}

mt_off() {
    lp_undo
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "$@" \
        "hold power until the logo appears"
    mt_down
}

mt_restart() {
    lp_undo
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "restarting"
    echo $blv 2> /dev/null > "$bl"
    say restart
    bounded_for 5 off_keep || say "restart mark not written"
    bounded_for 5 sync
    "$r/sbin/reboot" -n -f < /dev/null >> "$log" 2>&1
    say "restart failed, exit $?"
    dead_mark poweroff update
    mt_off
}

off_keep() {
    local b= w=
    [ -d "$d/kcrash" ] || return 0
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    read -r w 2> /dev/null < "$t/funeos.deadend"
    put "$d/kcrash/off" "${b:-none} ${w:-poweroff}"
}

mt_down() {
    lp_undo
    echo $blv 2> /dev/null > "$bl"
    say "power off"
    bounded_for 5 off_keep || say "power off mark not written"
    bounded_for 5 sync
    charge_on poweroff
    "$r/sbin/poweroff" -n -f < /dev/null >> "$log" 2>&1
    say "power off failed, exit $?"
}

lp_on() {
    echo on 2> /dev/null > "$r/sys/power/state"
}

lp_found() {
    local v=
    [ $fam = mt8590 ] && [ ! -s "$t/funeos.cpulimit" ] || return 0
    read -r v 2> /dev/null < "$r/sys/devices/system/cpu/cpufreq/hotplug/cpu_num_limit"
    if [ -z "$v" ]; then
        hold_say lp-found "screen off idle: cpu_num_limit not read, the undo leaves it"
    elif ! put "$t/funeos.cpulimit" "$v"; then
        hold_say lp-found "screen off idle: $t/funeos.cpulimit not written, the undo leaves cpu_num_limit"
    fi
    return 0
}

lp_quiet() {
    local p=$r/sys/power
    [ $fam = mt8590 ] || return 0
    echo funeos-lp 2> /dev/null > "$p/wake_lock" || hold_say lp-hold "screen off idle undo: funeos-lp not taken"
    grep -q '^dpidle_mode=1' "$p/dpidle_state" 2> /dev/null &&
        { echo mode 0 2> /dev/null > "$p/dpidle_state" || hold_say lp-mode "screen off idle undo: mode 0 not written"; }
    return 0
}

lp_undo() {
    local p=$r/sys/power c=$r/sys/devices/system/cpu/cpufreq/hotplug/cpu_num_limit a=$r/sys/class/rtc/rtc0/wakealarm
    local h=$hung v= m=
    [ $fam = mt8590 ] || return 0
    lp_quiet
    read -r v 2> /dev/null < "$t/funeos.cpulimit"
    read -r m 2> /dev/null < "$c"
    [ -z "$v" ] || [ "$m" = "$v" ] || echo "$v" 2> /dev/null > "$c" ||
        hold_say lp-limit "screen off idle undo: cpu_num_limit $v not written"
    m=
    read -r m 2> /dev/null < "$a"
    [ -z "$m" ] || echo 0 2> /dev/null > "$a" || hold_say lp-alarm "screen off idle undo: wakealarm not cleared"
    if ! bounded_for 10 lp_on; then
        hung=$h
        hold_say lp-on "screen off idle undo: on not written, funeos-lp kept"
        return 1
    fi
    grep -qw funeos-lp "$p/wake_lock" 2> /dev/null &&
        { echo funeos-lp 2> /dev/null > "$p/wake_unlock" || hold_say lp-lock "screen off idle undo: funeos-lp not unlocked"; }
    return 0
}

dlm_watch() {
    local i=0
    rm -f "$dlmp"
    setsid -- sh "$0" dlm $$ "$@" 3>&- < /dev/null >> "$log" 2>&1 &
    while [ ! -s "$dlmp" ] && [ $i -lt 50 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    [ -s "$dlmp" ] || say "download mode watch not recorded after 5 s"
}

cmd_dlm() {
    local o=$1 p rc=0 q= l= a= b= c= f=$r/usr/share/funeos/fonts/selawk.ttf w1=${2:-} w2=${3:-} w3=${4:-} w4=${6:-}
    local w5=${7:-}
    [ $fam = mt8590 ] || { echo "funeos.sh: dlm runs on the a30 series" >&2; exit 2; }
    dlm=1
    cnm=${5:-}
    { read -r a; read -r b; read -r c; } << EOF
$(fix_words)
EOF
    "$r/usr/bin/funeos-fbmsg" --chord 2000 "keep holding" "$f" "$w1" ${w2:+"$w2"} "$a" ${b:+"$b"} ${c:+"$c"} \
        ${w3:+"$w3"} ${w4:+"$w4"} ${w5:+"$w5"} &
    p=$!
    if put "$dlmp" "$p"; then
        wait "$p" || rc=$?
        read -r q 2> /dev/null < "$dlmp"
        read -r l 2> /dev/null < "$lock/pid"
        if [ "$q" != "$p" ] || { [ -n "$l" ] && [ "$l" != "$o" ]; }; then
            [ $rc != 0 ] || say "download mode keys held, watch $p stopped, no power off"
            exit 0
        fi
        rm -f "$dlmp"
        if [ $rc = 0 ]; then
            say "download mode keys held"
            mt_down
        else
            say "download mode watch $p exit $rc"
        fi
    else
        say "download mode watch $p not recorded in $dlmp, stopped"
        kill -TERM "$p" 2> /dev/null
        wait "$p"
    fi
    dlm=
    { read -r a; read -r b; read -r c; } << EOF
$(fix_words)
EOF
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$f" "$w1" ${w2:+"$w2"} "$a" ${b:+"$b"} ${c:+"$c"} ${w3:+"$w3"} \
        ${w4:+"$w4"} ${w5:+"$w5"}
    exit 0
}

dlm_stop() {
    local p= c= a b s x i=0
    [ $fam = mt8590 ] && [ -e "$dlmp" ] || return 0
    read -r p 2> /dev/null < "$dlmp"
    rm -f "$dlmp"
    case $p in ''|*[!0-9]*) return 0 ;; esac
    read -r c 2> /dev/null < "/proc/$p/comm"
    [ "$c" = funeos-fbmsg ] || return 0
    kill -TERM "$p" 2> /dev/null
    while [ $i -lt 20 ] && read -r a b s x 2> /dev/null < "/proc/$p/stat" && [ "$s" != Z ]; do
        sleep 0.1
        i=$((i + 1))
    done
    if read -r a b s x 2> /dev/null < "/proc/$p/stat" && [ "$s" != Z ]; then
        say "download mode watch $p still running after 2 s"
    else
        say "download mode watch $p stopped"
    fi
    return 0
}

dreboot_save() {
    [ -w "$r/proc/sysrq-trigger" ] && echo w 2> /dev/null > "$r/proc/sysrq-trigger"
    "$r/bin/dmesg" < /dev/null 2> /dev/null | hput
    crash_seen
    "$r/usr/bin/funeos-syncfs" "$r/data" < /dev/null >> "$log" 2>&1
}

stuck_msg() {
    local x="turn it off and on again" h=$hung
    [ "$stucksaid" != "$child" ] || return 0
    stucksaid=$child
    [ $fam != mt8590 ] || x="hold power for 12 s to restart"
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "not responding" "$x"
    hung=$h
}

dreboot() {
    local x p h off= why=${1:-in D}
    [ ! -e "$t/funeos.poweroff" ] || off=1
    if reboot_held; then
        hold_say dreboot "child $child $why, reboot held by dev/holdreboot"
        return 1
    fi
    if ! reboot_hold_ok "$d/dreboot" && [ -z "$off" ]; then
        say "child $child $why, reboot held off (last $hold_last, now ${hold_now:-?})"
        stuck_msg
        return 1
    fi
    x=
    read -r x 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    if ! put "$d/dreboot" "$hold_now${x:+ $x}" && [ -z "$off" ]; then
        say "child $child $why, stamp not written, no reboot"
        stuck_msg
        return 1
    fi
    say "child $child $why for 60 s, $([ -n "$off" ] && echo powering off || echo rebooting)"
    h=$hung
    [ "$why" = "in D" ] && [ $fam != mt8590 ] && [ -z "$off" ] &&
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "card not responding, restarting"
    bounded_for 30 dreboot_save
    hung=$h
    if reboot_held; then
        put "$d/dreboot" "$hold_last${x:+ $x} held" || say "child $child $why, held stamp not written"
        hold_say dreboot "child $child $why, reboot held by dev/holdreboot at the reboot"
        return 1
    fi
    card_close 5 hang
    say dreboot
    if [ $fam = mt8590 ]; then
        dead_mark poweroff hang
        mt_off "not responding"
        return 0
    fi
    charge_on dreboot
    if [ -n "$off" ] || [ -e "$t/funeos.poweroff" ]; then
        line_test_back dreboot
        charge_rest
        wdt_stop
        "$r/sbin/poweroff" -n -f
    else
        p=$(wdt_pid) && kill -9 "$p"
        "$r/sbin/reboot" -n -f
    fi
    return 0
}

ktext() {
    [ $fam = x1600 ] || return 0
    [ $kt = 1 ] || return 0
    if [ "$1" = fault ]; then
        "$r/usr/bin/funeos-ktext" "$kts" "$d/ktext.rec" "$t/funeos.ktext" fault < /dev/null >> "$log" 2>&1
        return 0
    fi
    ( setsid -- "$r/usr/bin/funeos-ktext" "$kts" "$d/ktext.rec" "$t/funeos.ktext" "$1" < /dev/null >> "$log" 2>&1 3>&- & )
}

ktext_mark() {
    local o= u= e= m=0 w=0 now x
    [ $kt = 1 ] || return 0
    read -r o 2> /dev/null < "$ktc"
    read -r u 2> /dev/null < "$t/funeos.usb"
    if [ $ktl = 0 ] && [ -e "$t/funeos.late" ]; then
        ktl=1
        e=late
    fi
    [ -z "$kto" ] || [ "$o" = "$kto" ] || { [ "$o" = 1 ] && e=${e:+$e,}cable-in || e=${e:+$e,}cable-out; }
    [ "$ktu" != storage ] || [ "$u" = storage ] || { e=${e:+$e,}storage-end w=10; }
    sd_on && m=1
    [ "$ktm" != 0 ] || [ $m = 0 ] || { e=${e:+$e,}mount w=10; }
    kto=$o
    ktu=$u
    ktm=$m
    [ -n "$e$ktp" ] || return 0
    now=
    read -r now x 2> /dev/null < "$r/proc/uptime"
    now=${now%%.*}
    case $now in '' | *[!0-9]*) return 0 ;; esac
    if [ -n "$e" ]; then
        ktp=${ktp:+$ktp,}$e
        w=$((now + w))
        [ $w -ge $((ktn + 10)) ] || w=$((ktn + 10))
        [ $ktd -ge $w ] || ktd=$w
    fi
    [ $now -ge $ktd ] || return 0
    e=$ktp
    ktp=
    ktn=$now
    ktext "$e"
}

taint_check() {
    local tv
    [ $fam = x1600 ] || [ $fam = a105 ] || return 0
    [ "$tainted_seen" = 1 ] && return 0
    [ -r "$r/proc/sys/kernel/tainted" ] || return 0
    tv=$(cat "$r/proc/sys/kernel/tainted" 2> /dev/null)
    case $tv in ''|*[!0-9]*) return 0 ;; esac
    [ $((tv & 128)) -ne 0 ] || return 0
    tainted_seen=1
    if [ $fam = a105 ]; then
        say "kernel tainted $tv, kernel log to kcrash"
        ( setsid -- "$r/usr/libexec/funeos-startkeep" oops < /dev/null > /dev/null 2>&1 3>&- & )
        return 0
    fi
    taint_reboot "$tv"
}

taint_save() {
    ktext fault
    [ -e "$d/hang.log" ] && mv -f "$d/hang.log" "$d/hang.log.1"
    "$r/bin/dmesg" < /dev/null 2> /dev/null | hput
    crash_seen
    "$r/usr/bin/funeos-syncfs" "$r/data" < /dev/null >> "$log" 2>&1
}

oops_card() {
    "$r/bin/dmesg" < /dev/null 2> /dev/null | awk '
        !on && /Oops:|BUG:|Unable to handle/ { on = 1 }
        on {
            n++
            if (/(^|[^a-z0-9])(v|ex)?fat([^a-z]|$)/ || /(^|[^a-z0-9])mmc/) hit = 1
            if (/Code:/ || n >= 60) exit
        }
        END { exit !hit }'
}

taint_reboot() {
    local x p h tv=$1
    if reboot_held; then
        tainted_seen=0
        hold_say taint "kernel tainted $tv, reboot held by dev/holdreboot"
        return 1
    fi
    if ! reboot_hold_ok "$d/taintreboot"; then
        say "kernel tainted $tv, reboot held off (last $hold_last, now ${hold_now:-?})"
        h=$hung
        bounded_for 30 ktext fault
        hung=$h
        return 1
    fi
    x=
    read -r x 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    put "$d/taintreboot" "$hold_now${x:+ $x}" ||
        { say "kernel tainted $tv, stamp not written, no reboot"; return 1; }
    say "kernel tainted $tv, rebooting"
    h=$hung
    bounded_for 30 taint_save
    hung=$h
    if reboot_held; then
        put "$d/taintreboot" "$hold_last${x:+ $x} held" || say "kernel tainted $tv, held stamp not written"
        tainted_seen=0
        hold_say taint "kernel tainted $tv, reboot held by dev/holdreboot at the reboot"
        return 1
    fi
    if oops_card; then
        say "kernel tainted $tv, the oops names the card's path, card not closed"
    else
        card_close 5 taint
    fi
    charge_on "taint reboot"
    p=$(wdt_pid) && kill -9 "$p"
    "$r/sbin/reboot" -n -f
    return 0
}

taint_notice() {
    local last bid x cur h=$hung
    [ $fam = x1600 ] || return 0
    [ -e "$t/funeos.taintnotice" ] && return 0
    read -r last bid x 2> /dev/null < "$d/taintreboot"
    [ -n "$bid" ] && [ "$bid" != held ] && [ "$x" != held ] || return 0
    read -r cur 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    [ -n "$cur" ] && [ "$bid" != "$cur" ] || return 0
    true > "$t/funeos.taintnotice"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "restarted after a system crash"
    hung=$h
    put "$d/taintreboot" "$last"
}

group_wait() {
    local i=0 next=10 w pw= since=0 kp=0 fed=1
    dstat=
    while group; do
        sleep 1
        taint_check
        i=$((i + 1))
        w=$(d_wchan)
        if [ -n "$w" ] && [ "$w" = "$pw" ]; then
            since=$((since + 1))
            [ $since != 1 ] || dstat=$(card_io)
        else
            since=0
            dstat=
        fi
        pw=$w
        if [ -z "$w" ] && kill_pending; then
            kp=$((kp + 1))
        else
            kp=0
        fi
        if [ $i -ge $next ]; then
            say "child $child alive after kill:$(group_states)"
            next=$((next + 60))
        fi
        [ $fed = 0 ] || [ $((since + kp)) = 0 ] || [ $since -ge 60 ] || [ $kp -ge 60 ] || wd_feed
        if [ $since -ge 60 ]; then
            fed=0
            dreboot
            since=0
            kp=0
            dstat=
        elif [ $kp -ge 60 ]; then
            fed=0
            dreboot "kill pending"
            kp=0
        fi
    done
    dstat=
}

card_io() {
    local c a b x y e f g h n
    c=$(card_disk) || return 1
    read -r a b x y e f g h n x 2> /dev/null < "$r/sys/block/$c/stat" || return 1
    echo "$a $e $n"
}

card_stuck() {
    local n
    [ -n "$dstat" ] && n=$(card_io) || return 1
    [ "${n% *}" = "${dstat% *}" ] && [ "${n##* }" -gt 0 ]
}

wd_open() {
    [ $fam = a105 ] || return 0
    wd_feed
    wdt_pid > /dev/null && return 0
    ( setsid -- "$r/usr/bin/funeos-wdt" "$wd" "$t/funeos-wdt.pid" 60 1000 "$t/funeos.wdfeed" 10 \
        < /dev/null >> "$log" 2>&1 & )
    ( wd_up & )
}

wd_up() {
    local i=0
    while ! wdt_pid > /dev/null; do
        [ $i -lt 50 ] || { say "wdt start failed"; return; }
        sleep 0.1
        i=$((i + 1))
    done
}

wd_feed() {
    [ $fam = a105 ] || return 0
    wdn=$((wdn + 1))
    put "$t/funeos.wdfeed" "$wdn"
}

cpu_floor() {
    local p m bad= b=$r/sys/devices/system/cpu/cpufreq
    set -- "$b"/policy*
    if [ ! -d "$1" ] && [ $fam = mt8590 ]; then
        b=$r/sys/devices/system/cpu
        set -- "$b/cpu0/cpufreq"
    fi
    for p in "$@"; do
        [ -r "$p/cpuinfo_min_freq" ] || continue
        m=
        read -r m < "$p/cpuinfo_min_freq"
        [ -n "$m" ] && echo "$m" 2> /dev/null > "$p/scaling_min_freq" && continue
        bad="$bad ${p#"$b"/}"
    done
    [ -z "$bad" ] || say "cpufreq floor reset failed:$bad"
}

gpu_rest() {
    local m= l= f= x
    [ -n "$gpd" ] || return 0
    read -r m 2> /dev/null < "$r$gpd/min_freq"
    read -r f 2> /dev/null < "$r$gpd/available_frequencies"
    set -f
    for x in $f; do
        case $x in *[!0-9]*) continue ;; esac
        if [ -z "$l" ] || [ "$x" -lt "$l" ]; then
            l=$x
        fi
    done
    set +f
    gpr=$m
    case $gpr in ''|*[!0-9]*) gpr=$gpt ;; esac
    [ "$gpr" -gt "${l:-$gpt}" ] && gpr=${l:-$gpt}
    say "gpu floor release $gpr to $gpd/min_freq, found ${m:-unread}, lowest ${l:-unread}"
}

gpu_put() {
    echo "$gpr" 2> /dev/null > "$r$gpd/min_freq" || say "gpu floor release $gpr not written to $gpd/min_freq"
}

gpu_floor() {
    [ -n "$gpr" ] || return 0
    ( gpu_put < /dev/null > /dev/null 2>&1 3>&- & )
}

dark_floor() {
    local m= f= h= x
    [ -n "$drn" ] || return 0
    read -r m 2> /dev/null < "$r$drn/max_freq"
    read -r f 2> /dev/null < "$r$drn/available_frequencies"
    set -f
    for x in $f; do
        case $x in *[!0-9]*) continue ;; esac
        if [ -z "$h" ] || [ "$x" -gt "$h" ]; then
            h=$x
        fi
    done
    set +f
    [ -n "$h" ] && [ "$m" = "$h" ] && return 0
    if [ -n "$h" ] && echo "$h" 2> /dev/null > "$r$drn/max_freq"; then
        x=
        read -r x 2> /dev/null < "$r$drn/max_freq"
        [ "$x" = "$h" ] && { say "memory clock limit $h to $drn/max_freq, found ${m:-unread}"; return 0; }
    fi
    say "memory clock limit ${h:-unread} not written to $drn/max_freq, found ${m:-unread}"
}

charger_read() {
    "$r/bin/dmesg" < /dev/null 2> /dev/null | tail -n 90 | sed -n "s/.*value  i=$1 ====  *//p" | tail -n 1
}

charger_put() {
    local i=0 v=
    while [ $i -lt 3 ]; do
        i=$((i + 1))
        case $1 in
            input:48) echo 0x00-0x48 ;;
            charge:1a) echo 0x03-0x1a ;;
        esac 2> /dev/null > "$chg"
        v=$(charger_read "$2")
        [ "$v" = "${1#*:}" ] && return 0
        say "charger $1 not taken, it reads ${v:-nothing}, try $i of 3"
        sleep 1
    done
    return 1
}

charger_back() {
    local k=$d/charge.bridge b= x= i n
    [ -e "$k" ] || return 0
    read -r b 2> /dev/null < "$k"
    read -r x 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    if [ -z "$b" ] || [ "$b" != "$x" ]; then
        say "charger record of an earlier start dropped, the kernel has set the charger since"
        rm -f "$k"
        return 0
    fi
    cat "$chg" < /dev/null > /dev/null 2>&1
    i=$(charger_read 0)
    n=$(charger_read 3)
    if [ -z "$i" ] || [ -z "$n" ]; then
        say "charger not read, 00 ${i:-nothing}, 03 ${n:-nothing}, its record kept, $1"
        return 0
    fi
    [ "$n" = 1a ] || charger_put charge:1a 3 || return 0
    case $i in
        48 | 58 | 66 | 7f) ;;
        *) charger_put input:48 0 || return 0 ;;
    esac
    say "charger back after usb audio, $1"
    rm -f "$k"
}

bridge_off() {
    local m= x i=0 h=$hung f=$r/sys/class/codec/codec_mode chg=$r/sys/bus/i2c/devices/0-006a/charge_info
    read -r m x 2> /dev/null < "$f"
    while [ "$m" = 3 ] && [ $i -lt 3 ]; do
        i=$((i + 1))
        bounded_for 5 sh -c 'echo 1 > "$1"' sh "$f"
        hung=$h
        if [ -n "$bleft" ]; then
            say "usb audio bridge left on, codec mode 1 not answered after 5 s, $1"
            return 0
        fi
        read -r m x 2> /dev/null < "$f"
        if [ "$m" = 1 ]; then
            say "usb audio bridge left on, codec mode 1 written, $1"
        else
            say "usb audio bridge left on, codec mode 1 not taken, it reads ${m:-nothing}, try $i of 3, $1"
            sleep 1
        fi
    done
    [ "$m" = 3 ] || charger_back "$1"
}

line_test_on() {
    local v= chg=$r/sys/bus/i2c/devices/0-006a/charge_info
    cat "$chg" < /dev/null > /dev/null 2>&1
    v=$(charger_read 2)
    case $v in
        7c | fc)
            echo 0x02-0x7d 2> /dev/null > "$chg"
            v=$(charger_read 2)
            say "charge line test on written, the charger reads 02 ${v:-nothing}, $1"
            ;;
        *) say "charge line test left as it is, the charger reads 02 ${v:-nothing}, $1" ;;
    esac
}

line_test_back() {
    local h=$hung
    [ $fam = dx160 ] || return 0
    bounded_for 2 line_test_on "$1"
    hung=$h
    return 0
}

usb_let_go() {
    local c= u= x f=$r/sys/bus/platform/drivers/usb20_otg/dwc_otg_conn_en
    read -r c x 2> /dev/null < "$f"
    read -r u x 2> /dev/null < "$k/UDC"
    [ "$c" = 0 ] && [ -n "$u" ] || return 0
    if echo 1 2> /dev/null > "$f"; then
        say "usb first connect let go, $1"
    else
        say "usb first connect not let go, $1"
    fi
}

charge_on() {
    [ $fam != dx160 ] || { usb_let_go "$1"; bridge_off "$1"; }
    [ $fam = m500 ] || return 0
    local h=$hung
    bounded_for 5 charge_put "$1"
    hung=$h
}

charge_put() {
    local c=$r/sys/class/power_supply/mp2731-charger s= v=
    [ ! -e "$c/status" ] || read -r s < "$c/status"
    case $s in
        Charging | Full) [ -e "$d/charge.mark" ] && s= ;;
        *) s= ;;
    esac
    if [ -z "$s" ]; then
        if echo 1 2> /dev/null > "$r/sys/bus/i2c/devices/2-004b/mp2731_charge_enable"; then
            true > "$t/funeos.charged"
            say "charge enable 1 written, $1"
        else
            say "charge enable 1 not written, $1"
        fi
    fi
    [ ! -e "$c/charge_control_limit" ] || read -r v < "$c/charge_control_limit"
    [ -n "$v" ] || say "charge current not read, $1"
    [ "$v" = 1000000 ] || return 0
    if echo 4000000 2> /dev/null > "$c/charge_control_limit"; then
        true > "$t/funeos.charged"
        say "charge current 4000000 put back, $1"
    else
        say "charge current 4000000 not put back, $1"
    fi
}

charge_rest() {
    [ $fam = m500 ] && [ -e "$t/funeos.charged" ] || return 0
    local o=
    [ ! -e "$r/sys/class/power_supply/mp2731-charger/online" ] || read -r o < "$r/sys/class/power_supply/mp2731-charger/online"
    [ "$o" != 0 ] || return 0
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "powering off"
    sleep 8
}

codec_trim() {
    local p=$r/sys/module/codec_cs43198_dual/parameters/warm_trim v=1
    [ -e "$p" ] || return 0
    [ -e "$d/dev/nowarmtrim" ] && v=0
    if echo $v 2> /dev/null > "$p"; then
        [ $v = 1 ] || say "codec warm trim off, dev/nowarmtrim"
    else
        say "codec warm trim write failed"
    fi
}

wd_release() {
    [ $fam = a105 ] || return 0
    [ -e "$lock/down" ] || wdt_stop
}

chargewait() {
    local last= seq polls=0 m=0
    say "charger mode with an install record, charge wait"
    rm -f "$t/funeos.reboot" "$t/funeos.poweroff" "$t/funeos.hb"
    (
        echo 0 2> /dev/null > "$r/proc/self/oom_score_adj" || exit 125
        FUNEOS_SYS=1
        export FUNEOS_SYS
        exec "$r/usr/bin/funeos" --chargewait
    ) 3>&- < /dev/null >> "$log" 2>&1 &
    child=$!
    put "$lock/child" "$child"
    while alive_child "$child"; do
        poll
        seq=
        [ -r "$t/funeos.hb" ] && read -r seq < "$t/funeos.hb"
        if [ -n "$seq" ] && [ "$seq" != "$last" ]; then
            last=$seq
            polls=0
            wd_feed
        else
            polls=$((polls + 1))
        fi
        if [ $polls -ge 10 ]; then
            say "charge wait: no heartbeat for $polls polls, killing $child"
            "$r/bin/kill" -9 "$child"
            break
        fi
    done
    wait "$child"
    rm -f "$lock/child"
    child=
    [ -e "$lock/stop" ] && quit "charge wait, stopped"
    if [ -e "$t/funeos.poweroff" ]; then
        say "charge wait: power off"
        rm -rf "$lock"
        "$r/sbin/poweroff"
        exit 0
    fi
    if [ -e "$t/funeos.reboot" ]; then
        say "charge wait: reboot"
        rm -rf "$lock"
        "$r/sbin/reboot"
        exit 0
    fi
    bounded "$r/usr/bin/funeos-abrefill" install-exit || m=$?
    card_android
    rm -rf "$lock"
    if [ $m = 3 ]; then
        say "charge wait: no mark, the android slot is not bootable, power off"
        "$r/sbin/poweroff"
    else
        say "charge wait: no mark, install exit $m, reboot"
        "$r/sbin/reboot"
    fi
    exit 0
}

norefill() {
    [ -e "$r/etc/funeos/norefill" ] && echo /etc/funeos/norefill && return 0
    [ -e "$d/dev/norefill" ] && echo dev/norefill
}

abrefill() {
    local n
    true > "$t/funeos.refilled"
    refilled=1
    n=$(norefill)
    if [ -n "$n" ]; then
        say "a/b refill off, $n"
    elif bounded "$r/usr/bin/funeos-abrefill"; then
        say "a/b refill"
    else
        say "a/b refill failed"
    fi
}

live_launcher() {
    local p
    p=$(cat "$lock/pid" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null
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
    local i p q s w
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
            kill -9 "$q" 2> /dev/null
            orphan=1
            w=0
            while group "$q" && [ $w -lt 25 ]; do
                sleep 0.2
                w=$((w + 1))
            done
            group "$q" && say "orphan $q still running after 5 s"
        fi
        rm -rf "$s"
    done
    return 1
}

late() {
    local why up x
    [ $fam = x1600 ] && [ ! -d "$t/funeos.late.run" ] || return 0
    if [ -e "$t/funeos.home" ]; then
        why=home
    elif [ "$1" = exit ]; then
        why=exit
    else
        up=
        read up x 2> /dev/null < "$r/proc/uptime"
        up=${up%%.*}
        case $up in ''|*[!0-9]*) return 0 ;; esac
        [ $up -ge $late_s ] || return 0
        why=uptime
    fi
    mkdir "$t/funeos.late.run" 2> /dev/null || return 0
    rec late start $why
    ( setsid -- sh -c 'echo 0 > "$FUNEOS_ROOT/proc/self/oom_score_adj"; exec "$FUNEOS_ROOT/usr/libexec/funeos-late"' \
        < /dev/null > /dev/null 2>> "$log" 3>&- & )
}

menu_live() {
    local p= s=
    [ -e "$t/funeos.menu.pid" ] && read -r p s 2> /dev/null < "$t/funeos.menu.pid"
    [ -n "$s" ] && [ "$(pstart "$p")" = "$s" ] && mpid=$p
}

menu_keep() {
    local p
    [ $fam = dx160 ] || return 0
    [ $mkeep = 0 ] && [ ! -e "$lock/stop" ] || return 0
    [ ! -e "$t/funeos.poweroff" ] && [ ! -e "$t/funeos.recovery" ] || return 0
    mkeep=1
    rec_proven || return 0
    ! menu_live || return 0
    (
        echo 0 2> /dev/null > "$r/proc/self/oom_score_adj"
        setsid -- "$r/usr/bin/funeos-writer" keep < /dev/null >> "$log" 2>&1 3>&- &
        p=$!
        echo "$p $(pstart $p)" > "$t/funeos.menu.pid"
    )
}

menu_stop() {
    local i=0
    while menu_live && [ $i -lt 50 ]; do
        [ $i != 0 ] || { say "recovery menu check stopped"; kill -TERM "$mpid" 2> /dev/null; }
        sleep 0.2
        i=$((i + 1))
    done
    rm -f "$t/funeos.menu.pid"
}

menu_wait() {
    local i=0
    while menu_live && [ $i -lt 90 ]; do
        [ $i != 0 ] || say "recovery being written, waiting for it"
        sleep 0.5
        i=$((i + 1))
    done
}

upt_aside() {
    local o=$t/funeos.uptaside n f= g i=1 w= q= same=no at
    [ -n "$build" ] || return 0
    case $(mnt_opts "$asd") in *,rw,*) ;; *) return 0 ;; esac
    for n in $rnames; do
        [ -n "$f" ] || [ ! -f "$asd/$n" ] || f=$asd/$n
    done
    [ -n "$f" ] || return 0
    at=$(ls -lni "$f" 2> /dev/null)
    rm -f "$o"
    bounded_for 20 setsid -- sh -c '"$@" > "$0"' "$o" "$r/usr/bin/funeos-fwsig" --list 0 "$f" || return 0
    read -r w 2> /dev/null < "$o"
    rm -f "$o"
    set -f
    set -- $w
    set +f
    [ $# -ge 12 ] || return 0
    read -r q 2> /dev/null < "$r/etc/funeos/seq"
    if [ "$4" = 1 ]; then
        [ "$7" != "$build" ] || same=yes
    elif [ "$1" = signed ] && [ -n "$q" ] && [ "$q" != 0 ] && [ "$5" = "$q" ]; then
        same=yes
    fi
    [ $same = yes ] || { say "${f##*/} on the card is not this build, or not read, its name stays"; return 0; }
    [ -n "$at" ] && [ "$(ls -lni "$f" 2> /dev/null)" = "$at" ] || { say "${f##*/} on the card changed while it was read, its name stays"; return 0; }
    g=$f.installed
    while [ -e "$g" ] || [ -L "$g" ]; do
        g=$f.installed.$i
        i=$((i + 1))
    done
    if bounded mv "$f" "$g" && bounded "$r/usr/bin/funeos-syncfs" "$asd"; then
        [ ! -f "$f.sig" ] || bounded mv "$f.sig" "$g.sig" || say "${f##*/}.sig not renamed"
        say "${f##*/} on the card is this build, renamed to ${g##*/}"
    else
        say "${f##*/} on the card is this build, not renamed"
    fi
}

upt_back() {
    local n o f= g q=
    upok=
    [ $fam = ap80 ] && [ $cfs = 1 ] || return 0
    case $(mnt_opts "$asd") in *,rw,*) ;; *) say "card not writable, no image name changed"; return 0 ;; esac
    read -r q 2> /dev/null < "$r/etc/funeos/seq"
    case $q in '' | *[!0-9]*) q=0 ;; esac
    for n in $rnames; do
        { [ -e "$asd/$n" ] || [ -L "$asd/$n" ]; } && return 0
    done
    for n in $rnames; do
        for g in "$asd/$n.installed" "$asd/$n.installed".[1-9]; do
            [ -f "$g" ] && [ ! -L "$g" ] || continue
            [ -z "$f" ] || [ "$g" -nt "$f" ] || continue
            bounded "$r/usr/bin/funeos-fwsig" --statement "$g" "$g.sig" "$q" || continue
            f=$g o=$asd/$n
        done
    done
    [ -n "$f" ] || return 0
    if ! bounded_for 60 "$r/usr/bin/funeos-fwsig" "$f" "$f.sig" "$q"; then
        say "${f##*/} on the card not signed, its name stays"
        gwhy="${o##*/} is not signed"
        return 1
    fi
    if bounded mv "$f" "$o"; then
        upok=${o##*/}
        [ ! -f "$f.sig" ] || bounded mv "$f.sig" "$o.sig" || say "${f##*/}.sig not renamed"
        bounded "$r/usr/bin/funeos-syncfs" "$asd" || say "card not synced after the rename"
        say "${f##*/} on the card renamed to ${o##*/} for the recovery"
    else
        say "${f##*/} on the card not renamed"
    fi
}

marks() {
    [ $rmode = 0 ] || return 0
    late "$1"
    [ $fam = x1600 ] && cardfw_mark
    ktext_mark
    if [ $seen_h = 0 ] && [ -e "$t/funeos.healthy" ]; then
        seen_h=1
        put_n 0
        rm -f "$net"
        [ "$board" = ap80 ] && grep -qw boot "$r/proc/jz/reset/reset" 2> /dev/null &&
            { echo boot 2> /dev/null > "$r/proc/jz/reset/reset" || say "boot not written to /proc/jz/reset/reset"; }
        [ $fam = ap80 ] && [ "$mode" != safe ] && rm -f "$d/crashnet.build"
        gl_fam && rm -f "$gls" "$glb"
        true > "$t/funeos.n0"
        say healthy
        [ -n "$1" ] || menu_keep
        [ $fam = ap80 ] && [ $cfs = 1 ] && ( upt_aside & )
    fi
    if [ $seen_s = 0 ] && [ -e "$t/funeos.stop" ]; then
        seen_s=1
        put_n 0
        true > "$t/funeos.n0"
        say stop
    fi
}

on_req() {
    [ -e "$lock/stop" ] || [ -e "$lock/restart" ] || return 0
    alive_child "$child" || return 0
    kill -TERM "$child" 2> /dev/null
    asked=1
}

bt_stop() {
    [ -e "$t/funeos-bt.ok" ] || [ -d "$t/funeos-bt.lock" ] || return 0
    (
        FUNEOS_BT_WAIT=1
        export FUNEOS_BT_WAIT
        bounded_for 4 sh "$r/usr/libexec/funeos-bt/funeos-bt" stop
    ) || say "funeos-bt stop failed, exit $?"
}

devlock_on() {
    [ "$(find "$r/tmp/funeos-devlock" -maxdepth 0 -type d -user 0 ! -perm /022 2> /dev/null)" = "$r/tmp/funeos-devlock" ]
}

a105_off() {
    local i=0 h=${FUNEOS_HOLD_S:-600}
    [ $fam = a105 ] || return 0
    case $h in
        ''|*[!0-9]*|0?*) h=600 ;;
        ??????????*) h=999999999 ;;
    esac
    trap on_req USR1
    wd_release
    while [ $i -lt $h ]; do
        if [ -e "$lock/stop" ]; then
            say "$1, held $i s, stopped"
            rm -f "$t/funeos.restart"
            return 0
        fi
        if [ -e "$lock/restart" ]; then
            say "$1, held $i s, restart"
            true > "$t/funeos.restart" || { put_n 0; put "$crashes" 0; put "$memx" 0; }
            rm -rf "$lock"
            nohup setsid -- sh "$0" > /dev/null 2>&1 < /dev/null 3>&- &
            exit 0
        fi
        sleep 1
        [ "$(cat "$r/sys/class/power_supply/bq25898-charger/online" 2> /dev/null)" = 1 ] ||
            devlock_on || i=$((i + 1))
    done
    say "$1, held $h s, power off"
    rm -rf "$lock"
    "$r/sbin/poweroff"
    exit 0
}

quit() {
    say "$1"
    gate_back
    wd_release
    gadget
    led=$r/sys/class/leds/sgm31324-leds/led_pattern
    [ -w "$led" ] && echo 0 2> /dev/null > "$led"
    [ $fam != m500 ] || [ ! -w "${led%/*}/write_pattern" ] ||
        printf 00000000000000000006 2> /dev/null > "${led%/*}/write_pattern"
    if [ $board = r1 ]; then
        led=$r/sys/class/leds
        [ -w "$led/red/trigger" ] && echo breathing 2> /dev/null > "$led/red/trigger"
        [ -w "$led/blue/brightness" ] && echo 0 2> /dev/null > "$led/blue/brightness"
    fi
    if [ $fam != ap80 ] && [ -f "$r/usr/libexec/funeos-wifi/funeos-wifi" ]; then
        sh "$r/usr/libexec/funeos-wifi/funeos-wifi" down < /dev/null > /dev/null 2>&1 ||
            say "funeos-wifi down failed, exit $?"
    fi
    bt_stop
    [ "$2" = off ] && a105_off "$1"
    if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
        tell "a restart asked during the quit is not taken"
    fi
    rm -f "$t/funeos.restart"
    rm -rf "$lock"
    exit 0
}

on_term() {
    local i=0
    if alive_child "$child"; then
        true > "$t/funeos.stop"
        kill -TERM "$child" 2> /dev/null
        [ -z "$gpr" ] || true > "$lock/stop"
        while [ -n "$gpr" ] && [ $i -lt 30 ] && alive_child "$child"; do
            sleep 0.1
            i=$((i + 1))
        done
    fi
    gpu_floor
    dark_floor
    charge_on term
    [ $rmode = 0 ] || lun_clear
    say term
    gate_back
    exit 0
}

upt_note() {
    local h=$hung o=$t/funeos.uptid n f= k= w= q= rc=0
    usame=yes
    if ! grep -q " $asd " "$r/proc/mounts" 2> /dev/null; then
        say "card not mounted, its image is taken as this build"
        return 0
    fi
    for n in $rnames; do
        [ -f "$asd/$n" ] || continue
        k=$f
        f=$asd/$n
    done
    if [ -z "$f" ]; then
        usame=no
        say "no image on the card"
        return 0
    fi
    if [ -z "$k" ]; then
        rm -f "$o"
        bounded_for 20 setsid -- sh -c '"$@" > "$0"' "$o" "$r/usr/bin/funeos-fwsig" --list 0 "$f" || rc=$?
        hung=$h
        [ -n "$bleft" ] || read -r w 2> /dev/null < "$o"
        rm -f "$o"
        set -f
        set -- $w
        set +f
        if [ $rc = 0 ] && [ -n "$build" ] && [ $# -ge 12 ] && [ "$4" = 1 ] && [ "$7" != "$build" ]; then
            usame=no
        elif [ $rc = 0 ] && [ $fam = ap80 ] && [ $# -ge 12 ] && [ "$1" = signed ] && [ "$4" = 0 ]; then
            read -r q 2> /dev/null < "$r/etc/funeos/seq"
            [ -z "$q" ] || [ "$5" = 0 ] || [ "$5" = "$q" ] || usame=no
        fi
    fi
    say "${f##*/} on the card: $([ $usame = no ] && echo another build || echo "this build, or not read")"
    return 0
}

recovery() {
    local a b c rc=0 why= rk= lty lnode lrec rw= same=$usame
    usame=
    if [ $fam = mt8590 ]; then
        card_close 30 poweroff
        rm -rf "$lock"
        dead_mark poweroff recovery
        mt_off "no recovery menu"
        exit 0
    fi
    if reboot_held; then
        hold_say recovery "recovery held by dev/holdreboot"
        cpend=
        return 2
    fi
    if [ $fam = x1600 ]; then
        if [ $hung != 0 ] || ! card_layout mmcblk0; then
            rw="card not read"
        elif [ "$lrec" = c ]; then
            rw="card has other partitions"
        elif [ "$lrec" != k ]; then
            rw="card not read"
        fi
        if [ -n "$rw" ]; then
            "$r/usr/bin/bootmode.sh" >> "$log" 2>&1 || say "bootmode.sh could not set the normal boot"
            if rescue_ok; then
                resc=recovery rwhy=$rw
                say "recovery refused on card mmcblk0: $rw, rescue"
                return 1
            fi
            say "recovery refused on card mmcblk0: $rw"
            crash_dead "recovery refused on card mmcblk0: $rw" "$rw" "stopped"
        fi
    fi
    if [ $fam = x1600 ] && ! "$r/usr/bin/bootmode.sh" Recovery >> "$log" 2>&1; then
        if rescue_ok; then
            resc=recovery rwhy=
            say "bootmode.sh could not set recovery, rescue"
            return 1
        fi
        say "bootmode.sh could not set recovery"
        crash_dead "recovery does not start" "recovery does not start" "stopped"
    fi
    if reboot_held; then
        hold_say recovery "recovery held by dev/holdreboot at the reboot, boot mode set to recovery"
        cpend=
        return 2
    fi
    if slot player player.new player.gone player.prev player.prev.next player.allow player.back; then
        [ -n "$same" ] || { upt_note; same=$usame usame=; }
    else
        same=no
    fi
    if [ $same = yes ] && ! plslot 30 remove flash; then
        if [ $fam = x1600 ]; then
            "$r/usr/bin/bootmode.sh" >> "$log" 2>&1 || say "bootmode.sh could not set the normal boot"
        fi
        gate_back
        plfail "player update not removed${pline:+: $pline}" "player update not removed"
        return 1
    fi
    if [ $fam != x1600 ] && [ -e "$r/proc/jz/reset/reset" ]; then
        card_unrw
        gate_ro || rc=$?
        if [ $rc != 1 ]; then
            card_close 30 reset
            [ -z "$ckeep" ] || rk=$clist
        fi
        if [ $rc = 1 ]; then
            why="card $asd not remounted read only, recovery reset not written"
        elif ! bounded sync; then
            why="sync not done, recovery reset not written"
        else
            [ $fam != ap80 ] || [ ! -e "$d/fatcheck.vol" ] || vol_reopen 's/ closed [^ ]*$//' ||
                say "fatcheck.vol lines not reopened before recovery"
            if ! echo recovery 2> /dev/null > "$r/proc/jz/reset/reset"; then
                why="recovery reset not written"
            elif ! grep -qw boot "$r/proc/jz/reset/reset" 2> /dev/null; then
                why="recovery reset returned"
            fi
        fi
    elif [ $fam != x1600 ]; then
        why="recovery reset not written"
    fi
    if [ -n "$why" ]; then
        say "$why"
        echo $blv 2> /dev/null > "$bl"
        { read -r a; read -r b; read -r c; } << EOF
$(fix_words)
EOF
        [ -z "$rk" ] || cpend=$rk
        dead_mark deadend recovery
        card_close 30 deadend:recovery
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "stopped" \
            "recovery does not start" "$a" ${b:+"$b"} ${c:+"$c"}
        quit "recovery does not start"
    fi
    rc=0
    card_close 30 recovery || rc=$?
    rfix_term
    rm -rf "$lock"
    if [ $rc = 1 ]; then
        { [ $fam != x1600 ] && [ $fam != ap80 ]; } || bounded down_mark
        bounded "$r/usr/bin/funeos-syncfs" "$r/data"
        "$r/sbin/reboot" -n -f
    else
        "$r/sbin/reboot"
    fi
    exit 0
}

devbad() {
    { [ -e "$d/dev/funeos" ] || [ -L "$d/dev/funeos" ]; } || return 1
    [ "$(find "$d" "$d/dev" -maxdepth 0 -type d -user "$(id -u)" ! -perm /022 2> /dev/null)" = "$d
$d/dev" ] || return 0
    [ "$(find "$d/dev/funeos" -type f -user "$(id -u)" ! -perm /022 2> /dev/null)" != "$d/dev/funeos" ]
}

devbin() {
    [ -x "$d/dev/funeos" ] && ! devbad
}

devrefused() {
    devsaid=1
    say "dev binary refused, it or its dirs not owned by uid $(id -u) or group or world writable$1"
}

devtrust() {
    local want= got
    read -r want 2> /dev/null < "$r/etc/funeos/trust"
    [ -n "$want" ] || return 0
    got=$(tail -c 64 "$d/dev/funeos" 2> /dev/null | tail -n 1)
    case $got in
        "funeos-trust release" | "funeos-trust fwtest" | "funeos-trust testkey") ;;
        *)
            [ -z "$1" ] || say "dev binary ends in no trust line, its trust read by a whole file grep"
            got=$(grep -x -F -e "funeos-trust release" -e "funeos-trust fwtest" -e "funeos-trust testkey" "$d/dev/funeos" 2> /dev/null)
            ;;
    esac
    got=${got#funeos-trust }
    [ "$got" = "$want" ] && return 0
    case $got in
        release | fwtest | testkey) ;;
        '') got=none ;;
        *) got=mixed ;;
    esac
    if [ -f "$d/dev/trustmix" ] && [ ! -L "$d/dev/trustmix" ]; then
        [ -z "$1" ] || say "dev binary trust $got on a $want image, started under dev/trustmix"
        return 0
    fi
    [ -z "$1" ] || say "dev binary trust $got on a $want image, not started, $bin instead"
    return 1
}

slot() {
    local p
    [ $fam = x1600 ] || [ $fam = a105 ] || [ $fam = m500 ] ||
        { { [ $fam = mt8590 ] || [ $fam = ap80 ] || [ $fam = dx160 ]; } && [ -f "$r/usr/bin/funeos-plslot" ] &&
            [ ! -L "$r/usr/bin/funeos-plslot" ]; } || return 1
    for p in "$@"; do
        { [ -e "$d/$p" ] || [ -L "$d/$p" ]; } && return 0
    done
    return 1
}

slot_id() {
    local m s=$d/player/statement
    slot player || { echo none; return 0; }
    [ -f "$s" ] && [ ! -L "$s" ] && m=$(head -c 512 "$s" 2> /dev/null | md5sum) || m=unread
    echo "${m%% *}"
}

plslot() {
    local h=$hung s=$1 o=$t/funeos.plslot rc=0
    shift
    pline=
    rm -f "$o"
    bounded_for "$s" setsid -- sh -c '"$@" > "$0"' "$o" "$r/usr/bin/funeos-plslot" "$@" || rc=$?
    hung=$h
    if [ -n "$bleft" ]; then
        rc=124
    else
        read -r pline 2> /dev/null < "$o"
    fi
    rm -f "$o"
    return $rc
}

plfail() {
    if rescue_ok; then
        resc=package rwhy=$1
        [ $fam != mt8590 ] || rwhy=$2
        say "$1, rescue"
        return 0
    fi
    [ $fam = a105 ] && to_rec "$1" "$2" "$1" package
    if [ $fam = m500 ] || [ $fam = dx160 ]; then
        rec_package "$1" "$2" "$3"
        return 0
    fi
    if [ $fam = mt8590 ]; then
        mt_back "$1" "$2" "$3"
        return 0
    fi
    say "$1, no rescue"
    crash_dead "$1" "$2"
}

mt_back() {
    local p i=0 rc=0 h=${FUNEOS_HOLD_S:-600} a b st x s
    case $h in
        ''|*[!0-9]*|0?*) h=600 ;;
        ??????????*) h=999999999 ;;
    esac
    say "$1, way back"
    echo $blv 2> /dev/null > "$bl"
    "$r/usr/bin/funeos-fbmsg" --chord 2000 "starting the built in player" "$r/usr/share/funeos/fonts/selawk.ttf" \
        "$2" "hold play and volume down for 2 s" "to use the built in player" 3>&- < /dev/null >> "$log" 2>&1 &
    p=$!
    while read -r a b st x 2> /dev/null < "/proc/$p/stat" && [ "$st" != Z ]; do
        if [ -e "$lock/stop" ] || [ -e "$lock/restart" ] || [ $i -ge $h ]; then
            kill -TERM "$p" 2> /dev/null
            wait "$p" 2> /dev/null
            if [ $i -lt $h ]; then
                say "$1, held $i s, stop or restart asked"
                return 1
            fi
            say "$1, held $h s, power off"
            dead_mark poweroff hold
            card_close 30 poweroff
            mt_off "$2"
            quit "$1, power off failed"
        fi
        wd_feed
        sleep 1
        s=
        read -r s 2> /dev/null < "$r/sys/class/power_supply/battery/status"
        case $s in
            Charging | Full)
                [ "$(cat "$r/sys/class/power_supply/usb/online" 2> /dev/null)" = 1 ] ||
                    [ "$(cat "$r/sys/class/power_supply/dc/online" 2> /dev/null)" = 1 ] || s=
                ;;
            *) s= ;;
        esac
        [ -n "$s" ] || devlock_on || i=$((i + 1))
    done
    wait "$p" || rc=$?
    dlm=1
    [ $rc = 0 ] || crash_dead "$1, way back screen exit $rc" "$2"
    say "$1, way back keys held"
    if put_n 0 && put "$crashes" 0 && put "$memx" 0; then
        plslot 30 remove rescue ||
            crash_dead "$1, player update not removed${pline:+: $pline}" "player update not removed"
    elif [ "$3" = full ]; then
        say "$1, counts not reset, removing first"
        plslot 30 remove rescue ||
            crash_dead "$1, player update not removed${pline:+: $pline}" "player update not removed"
        put_n 0 && put "$crashes" 0 && put "$memx" 0 || say "$1, counts not reset after the removal"
    else
        crash_dead "$1, counts not reset" "player update not removed"
    fi
    ! slot player || crash_dead "$1, player update still there" "player update not removed"
    dlm=
    say "$1, player package removed"
    return 0
}

plpick() {
    local rc=0 a b st x g me w
    pver=
    plslot 10 pick || rc=$?
    if [ -n "$bleft" ]; then
        read -r a b st x g x 2> /dev/null < "/proc/$bleft/stat"
        read -r a b st x me x 2> /dev/null < "/proc/$$/stat"
        if [ "$g" = "$bleft" ] && [ "$g" != "$me" ]; then
            kill -9 -"$g" 2> /dev/null && say "funeos-plslot pick group $g killed"
        else
            say "funeos-plslot pick $bleft in group ${g:-none}, not killed"
        fi
    fi
    w=${pline#* }
    case $rc:$pline in
        "0:run "*)
            pver=${w%% *}
            pbin=$d/player/funeos
            say "player package $pver"
            ;;
        "1:none" | "3:off pin "*) say "player package $pline" ;;
        "5:damaged "*)
            plfail "player update damaged: $w" "player update damaged"
            return 1
            ;;
        *)
            say "funeos-plslot pick exit $rc${pline:+, $pline}"
            plfail "player update check failed" "player update check failed"
            return 1
            ;;
    esac
    [ -z "$resc" ]
}

plresult() {
    local l="fune $hver not installed: $1"
    case $2:$1 in
        1:card | 1:battery | 1:busy | 1:rescue)
            quiet_mark "$1" "$3"
            return 0
            ;;
        1:*) l="quiet $l" ;;
    esac
    say "$l"
    rm -f "$d/player.result.tmp" && (umask 077 && echo "$l" > "$d/player.result.tmp") &&
        mv -f "$d/player.result.tmp" "$d/player.result"
}

plinstall() {
    local l="$1" rc=0 h x m y w q= b= cdir= own= c lty lnode lrec
    case $l in
        "install "*) l="player ${l#install }" ;;
        "back "*) b=1 ;;
        *) q=1 ;;
    esac
    if ! hand_read "$l"; then
        say "exit $status, player handoff refused"
        [ -z "$q" ] || quiet_mark handoff "$1"
        return 0
    fi
    if [ -z "$b" ] || [ ! -e "$r/etc/funeos/keepdata" ]; then
        while read -r x m y x; do
            [ "$m" = "$asd" ] && cdir=$asd
        done < "$r/proc/mounts"
        if [ -z "$cdir" ] && c=$(card_disk) && [ -e "$r$blk/$c" ] && card_layout "$c" && [ -n "$lty" ] &&
            [ -e "$r$blk/$lnode" ] && fmtpend "$c" "$lnode"; then
            mkdir -p "$t/mnt-pkg"
            [ $hung = 0 ] && bounded "$r/bin/mount" -t $lty -o ro,nodev,nosuid,noexec "$r$blk/$lnode" "$t/mnt-pkg" &&
                cdir=$t/mnt-pkg own=1
        fi
        if [ -z "$cdir" ]; then
            say "exit $status, fune $hver not installed, the card not read"
            plresult card "$q" "$1"
            return 0
        fi
    fi
    h=$hung
    bounded_for 10 sh "$r/usr/libexec/funeos-datafw" battery || rc=$?
    hung=$h
    if [ $rc != 0 ]; then
        [ -z "$own" ] || bounded "$r/bin/umount" "$t/mnt-pkg"
        say "exit $status, fune $hver not installed, battery"
        plresult battery "$q" "$1"
        return 0
    fi
    pst=$(slot_id)
    y=
    read -r y 2> /dev/null < "$bl"
    if [ "${1%% *}" != quiet ] || [ "$y" != 0 ]; then
        echo $blv 2> /dev/null > "$bl"
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "installing fune $hver"
        cnt=1
    fi
    plslot 300 install ${q:+--quiet} ${b:+--back} ${cdir:+--card "$cdir"} "$board" "$himg" "$hver" "$hseq" "$hsize" \
        "$hmt" "$hneed" || rc=$?
    [ -z "$own" ] || bounded "$r/bin/umount" "$t/mnt-pkg"
    slot_reset
    pst=
    say "exit $status, funeos-plslot install exit $rc${pline:+, $pline}"
    if [ $rc != 0 ] && slot player.job; then
        rc=0
        plslot 30 clean || rc=$?
        say "exit $status, funeos-plslot clean exit $rc${pline:+, $pline}"
        [ $rc = 0 ] || [ -e "$d/player.result" ] || plresult rescue "$q" "$1"
        return 0
    fi
    case $rc in [1-9] | 1[0-3] | 15) w=$pline ;; esac
    case $w in '' | *[!a-z]*) w=rescue ;; esac
    [ $rc = 0 ] || [ -e "$d/player.result" ] || plresult "$w" "$q" "$1"
}

fix_words() {
    if [ $fam = mt8590 ] && [ -n "$dlm" ]; then
        echo "to reinstall, plug it into a computer"
        echo "and hold play and volume down"
        [ -z "$cnm" ] || echo "or hold power for 12 s to try again"
        return 0
    fi
    if [ $fam = mt8590 ]; then
        echo "hold power for 12 s to restart"
        return 0
    fi
    if [ $fam = x1600 ] && case ${lrec:-} in c | -) true ;; *) false ;; esac &&
        case ${lty:-} in vfat | exfat) true ;; *) false ;; esac; then
        echo "to reinstall, copy $board.upt"
        echo "to a card with one partition"
        echo "then hold volume up at power on"
        return 0
    fi
    if [ -n "$ktwin" ]; then
        echo "to reinstall, copy $ktwin"
        if [ -e "$sd/$board.upt.sig" ]; then
            echo "to $board.upt, delete $board.upt.sig"
        else
            echo "on the card to $board.upt"
        fi
        echo "then hold volume up at power on"
        return 0
    fi
    if rec_ok && [ $fam = dx160 ]; then
        echo "unplug the cable"
        echo "then hold play at power on"
        echo "for the recovery menu"
    elif rec_ok; then
        echo "hold play at power on"
        echo "for the recovery menu"
    elif [ $fam = dx160 ] || [ $fam = r4 ]; then
        echo "reinstall from a computer"
        [ -z "${cnm:-}" ] || echo "or turn it off and on to try again"
    elif [ $fam = a105 ]; then
        echo "hold volume down at power on"
        echo "then pick BOOT ANDROID"
    elif [ -n "$kept" ]; then
        echo "to reinstall, hold volume up at power on"
    elif [ $fam = ap80 ]; then
        echo "to reinstall, copy the original update.upt"
        echo "to the card as ap80.upt"
        echo "then hold previous at power on"
    elif slot player; then
        echo "to reinstall, copy another $board.upt to the card"
        echo "then hold volume up at power on"
    else
        echo "to reinstall, copy the original $board.upt to the card"
        echo "then hold volume up at power on"
    fi
}

gate_msg() {
    local a b c
    if [ -n "${gmenu:-}" ]; then
        say "recovery gate: $1, menu"
        gate_back
        gwhy=$2
        return 1
    fi
    say "crash net: $1, no recovery"
    echo $blv 2> /dev/null > "$bl"
    if [ -n "${3:-}" ]; then
        a=
        [ $fam != mt8590 ] || a="hold power for 12 s to restart"
        dead_mark deadend gate
        card_close 30 deadend:gate
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "$2" "$3" ${a:+"$a"}
        return 1
    fi
    { read -r a; read -r b; read -r c; } << EOF
$(fix_words)
EOF
    dead_mark deadend gate
    card_close 30 deadend:gate
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" "$2" "$a" \
        ${b:+"$b"} ${c:+"$c"}
    return 1
}

gate_back() {
    if [ -n "$gate_own" ]; then
        umount "$gate_v" 2> /dev/null || say "crash net: $gate_v not unmounted"
    elif [ -n "$gate_v" ]; then
        bounded "$r/bin/mount" -o remount,rw "$gate_v" || say "crash net: $gate_v not remounted rw"
    fi
    gate_v=
    gate_own=
    cpend=
}

card_unrw() {
    [ $fam = ap80 ] || return 0
    case $(mnt_opts "$asd") in *,rw,*) ;; *) return 0 ;; esac
    mtp_strays
    rm -f "$t/funeos.cardrw"
    bounded "$r/usr/bin/funeos-syncfs" "$asd" && bounded "$r/bin/umount" "$asd" && return 0
    cpend="card $asd not unmounted from rw"
    say "$cpend"
    return 0
}

gate_ro() {
    local v= m x o= mo= i=
    [ -r "$r/proc/mounts" ] || return 1
    while :; do
        v= mo=
        while read -r x m x o x; do
            [ "$m" = "$asd" ] && v=$asd && mo=$o
        done < "$r/proc/mounts"
        [ -n "$v" ] || return ${i:-2}
        case ,$mo, in
            *,ro,*) return 0 ;;
        esac
        [ -z "$i" ] || return 1
        bounded "$r/bin/mount" -o remount,ro "$v" || return 1
        gate_v=$v i=1
    done
}

recovery_gate() {
    local v= x dev n f rc=0 seq=0 lty lnode lrec gmenu=1 seen=$upok
    upok=
    mtp_strays
    read -r seq 2>/dev/null < "$r/etc/funeos/seq"
    case $seq in '' | *[!0-9]*) seq=0 ;; esac
    card_unrw
    gate_ro || rc=$?
    [ $rc != 1 ] || { gate_msg "card $asd not remounted read only" "card busy"; return 1; }
    if [ $rc = 0 ]; then
        v=$asd
    else
        x=
        read -r x 2>/dev/null < "$lun"
        [ -z "$x" ] || { gate_msg "card exported" "usb storage on" "eject on the host first"; return 1; }
        [ $hung = 0 ] || { gate_msg "card device hung" "card not responding"; return 1; }
        [ -e "$r/dev/mmcblk0" ] || { gate_msg "no card" "no card"; return 1; }
        card_layout mmcblk0 || { gate_msg "card mmcblk0 layout not read" "card error"; return 1; }
        [ "$lnode" != - ] || { gate_msg "no card" "no card"; return 1; }
        dev=$r/dev/$lnode
        rc=0
        fmtpend mmcblk0 "$lnode" || rc=$?
        [ $rc != 9 ] || { gate_msg "card $dev format not finished" "format not finished"; return 1; }
        [ $rc = 0 ] || { gate_msg "card $dev format record not read" "card error"; return 1; }
        v=$t/funeos.recmnt
        mkdir -p "$v"
        [ -n "$lty" ] && bounded "$r/bin/mount" -t $lty -o ro "$dev" "$v" ||
            { gate_msg "card $dev not mounted read only" "card error"; return 1; }
        gate_v=$v
        gate_own=1
    fi
    f=
    for n in $rnames; do
        { [ -e "$v/$n" ] || [ -L "$v/$n" ]; } && f=1
    done
    if [ -z "$f" ]; then
        gate_back
        gwhy="no card image"
        return 1
    fi
    for n in $rnames; do
        f=$v/$n
        [ -e "$f" ] || [ -L "$f" ] || continue
        [ "$n" != "$seen" ] || continue
        rc=0
        bounded_for 60 "$r/usr/bin/funeos-fwsig" "$f" "$f.sig" "$seq" || rc=$?
        [ $rc = 0 ] && continue
        gate_back
        case $rc in
            4) gate_msg "$n for another board" "$n is for another player" ;;
            6) gate_msg "$n older, seq under $seq" "$n is too old" ;;
            *) gate_msg "$n not signed, funeos-fwsig $rc" "$n is not signed" ;;
        esac
        return 1
    done
    say "recovery gate: card images checked"
}

arm() {
    local h=$hung
    if bounded_for 120 "$r/usr/bin/funeos-abrefill" arm --player-off ${4:+"$4"} ${5:+--version "$5"} "$1" \
        "$2"; then
        say "$3, $1${4:+ $4} armed from $2, reboot"
        fix_card cut
        rm -rf "$lock"
        "$r/sbin/reboot"
        exit 0
    fi
    if [ -n "$bleft" ]; then
        kill -9 "$bleft" 2> /dev/null
        wait "$bleft" 2> /dev/null
        hung=$h
        bounded "$r/usr/bin/funeos-abrefill" clear || say "$3, the install record was not cleared"
    fi
    say "$3, $1 not armed from $2"
    return 1
}

a105_msg() {
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" "$@"
}

to_rec() {
    local i=0 rc=0 l2="$2" e="$4"
    if ! put_n 0; then
        say "$1, runs not reset"
        dead_mark deadend torec
        card_close 30 deadend:torec
        a105_msg "$l2" "hold volume down at power on" "then pick BOOT ANDROID"
        quit "$3" off
    fi
    dead_mark countdown torec
    if [ -n "$e" ] || [ "$5" = package ]; then
        a105_msg "$l2" "recovery starts in 10 s" "pick BUILT IN PLAYER"
    else
        a105_msg "$l2" "recovery starts in 10 s" "pick START IN SAFE MODE" "or reinstall from a computer"
    fi
    while [ $i -lt 5 ]; do
        [ -e "$lock/stop" ] && quit "$1, recovery held by a stop"
        wd_feed
        sleep 2
        i=$((i + 1))
    done
    [ -e "$lock/stop" ] && quit "$1, recovery held by a stop"
    if adb_want; then
        bounded "$r/usr/bin/funeos-abrefill" crash ${e:+"$e"} adb || rc=$?
    else
        bounded "$r/usr/bin/funeos-abrefill" crash ${e:+"$e"} || rc=$?
    fi
    if [ $rc = 0 ]; then
        say "$1, crash net, recovery"
        card_close 30 recovery
        rm -rf "$lock"
        "$r/sbin/reboot"
        exit 0
    fi
    if [ -n "$bleft" ]; then
        kill -9 "$bleft" 2> /dev/null
        wait "$bleft" 2> /dev/null
        bounded "$r/usr/bin/funeos-abrefill" clear || say "$1, the install record was not cleared"
    fi
    if [ $rc = 3 ]; then
        say "$1, crash net, no boot try left"
        dead_mark deadend torec
        card_close 30 deadend:torec
        a105_msg "$l2" "android starts at the next power on"
    else
        say "$1, crash net, recovery not written"
        dead_mark deadend torec
        card_close 30 deadend:torec
        a105_msg "$l2" "hold volume down at power on" "then pick BOOT ANDROID"
    fi
    quit "$3" off
}

rec_ok() {
    [ $fam = m500 ] || { [ $fam = dx160 ] && [ -f "$t/funeos.menu" ]; }
}

rec_proven() {
    [ $fam != dx160 ] || bounded "$r/usr/bin/funeos-writer" proven
}

rec_auto() {
    rec_ok && rec_proven
}

rec_word() {
    [ $fam != dx160 ] || { run_dir && echo recovery 2> /dev/null > "$t/funeos.rebootcmd"; }
}

rec_reboot() {
    if [ $fam = dx160 ]; then
        rfix_term
        "$r/sbin/reboot"
    else
        charge_on reboot
        "$r/sbin/reboot" -n -f
    fi
    exit 0
}

rec_menu() {
    menu_wait
    menu_stop
    if ! rec_ok; then
        say "$3, no recovery menu"
    elif put_n 0 && put "$d/recovery.want" "$1${4:+ $4}"; then
        card_close 30 $2
        if bounded "$r/usr/bin/funeos-syncfs" "$r/data" && rec_word; then
            say "$3, recovery"
            rec_reboot
        fi
        rm -f "$d/recovery.want"
        say "$3, recovery request not synced"
    else
        say "$3, recovery request not written"
    fi
}

rec_package() {
    dlogs=
    dead_logs held && dlogs=1
    rm -f "$gls" "$glb"
    put "$crashes" 0 && put "$memx" 0 || say "$1, counts not reset"
    if rec_auto; then
        rec_menu package package:recovery "$1" "$2"
    else
        say "$1, no recovery menu"
        [ $fam != dx160 ] || set -- "$1" "$2" full
    fi
    [ "$3" = full ] || crash_dead "$1, recovery menu not opened" "$2"
    say "$1, no recovery request, the player update goes first"
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" \
        "starting the built in player" "$2"
    plslot 30 remove rescue && ! slot player ||
        crash_dead "$1, player update not removed${pline:+: $pline}" "player update not removed"
    put_n 0 && put "$crashes" 0 && put "$memx" 0 || say "$1, counts not reset after the removal"
    dlogs=
    say "$1, player package removed"
}

crashnet() {
    local e=crash w="n $1" q="crash net" l="crashed 3 times in a row" rw="no crash record"
    if [ "$2" = memory ]; then
        e=memory w="m $1, memory over the gate" q="memory over the gate" rw="no record"
        l="memory limit 3 times"
    elif [ "$2" = graphics ]; then
        w="gl helper stuck $1 times" q="gl helper stuck twice" l="graphics stopped twice"
    elif [ $fam = a105 ] || [ $fam = mt8590 ]; then
        w="$w, c $c"
    fi
    [ $fam != dx160 ] || menu_wait
    if { [ $fam = x1600 ] || [ $fam = a105 ] || [ $fam = ap80 ]; } && slot player && ! { devbin && devtrust; }; then
        [ $e != memory ] || l="used too much memory 3 times"
        l="player update $l"
        e=package
    fi
    [ $fam = a105 ] && to_rec "$w" "$l" "$q" "" $e
    if rec_auto; then
        if devbin && devtrust; then
            say "$w, dev binary, no recovery"
            [ "$2" = graphics ] || return 0
            rm -f "$gls" "$glb"
            crash_dead "$q" "$l"
        fi
        if slot player; then
            [ $e != memory ] || l="used too much memory 3 times"
            plfail "$w, crash net, player update" "player update $l"
            slot player || rm -f "$gls" "$glb"
            return 1
        fi
        dlogs=
        dead_logs held && dlogs=1
        rm -f "$gls" "$glb"
        rec_menu $e crashnet:recovery "$w, crash net"
        crash_dead "$q" "$l"
    fi
    if [ $fam = dx160 ] && slot player && ! { devbin && devtrust; }; then
        [ $e != memory ] || l="used too much memory 3 times"
        plfail "$w, crash net, player update" "player update $l"
        return 1
    fi
    if [ $fam = dx160 ] || [ $fam = r4 ]; then
        say "$w, $fam, no recovery"
        cnm=
        if [ $fam = r4 ]; then
            { boot_mark "$cnb" && cnm=1; } ||
                say "$w, crash net boot mark not written to $cnb, a power cycle keeps n"
        fi
        crash_dead "$q" "$l"
    fi
    if [ $fam = mt8590 ]; then
        if slot player; then
            [ $e != memory ] || l="used too much memory 3 times"
            plfail "$w, crash net, player update" "player update $l"
            return 0
        fi
        if rescue_ok; then
            resc=$e
            say "$w, crash net, rescue"
            return 0
        fi
        dlm=
        [ $e = crash ] && [ $1 -ge 3 ] && dlm=1
        say "$w, crash net, no recovery"
        cnm=
        [ -z "$dlm" ] || { boot_mark "$cnb" && cnm=1; } ||
            say "$w, crash net boot mark not written to $cnb, a power cycle keeps n"
        crash_dead "$q" "$l"
    fi
    if [ $fam = x1600 ]; then
        cardfw_net
        if ! put "$d/crashnet.build" "$build"; then
            say "$w, crash net mark not written"
            if ! rescue_ok; then
                [ $e = crash ] || crash_dead "$q, crash net mark not written" "$l"
                crash_dead "crash net mark not written" "crash record not saved"
            fi
            rwhy=$rw
        fi
        if rescue_ok; then
            resc=$e
            [ $e != package ] || rwhy=$l
            say "$w, crash net, rescue"
            return
        fi
        say "$w, crash net, no rescue"
        crash_dead "$q" "$l"
    fi
    if [ $fam = ap80 ] || { [ $fam = none ] && [ $e = crash ]; }; then
        if rescue_ok; then
            resc=$e
            [ $e != package ] || rwhy=$l
            say "$w, crash net, rescue"
            return
        fi
        say "$w, crash net, no recovery"
        crash_dead "$q" "$l"
    fi
}

crash_dead() {
    local lm= lm2= lm3= web= a= b= c= lty lnode lrec
    if [ $fam = x1600 ]; then
        card force
        kept_k "$sd"
        [ $hung != 0 ] || card_layout mmcblk0
    fi
    case $fam in
        x1600 | mt8590 | a105 | dx160 | ap80 | m500 | r4)
            [ -n "${dlogs:-}" ] || { dead_logs && dlogs=1; }
            [ ! -f "$r/usr/libexec/funeos-web/funeos-web" ] || web="logs in WEB UI after the next start"
            if [ "${dlogs:-}" = 1 ]; then
                lm="logs copied" lm2="in funeos-logs on the card"
            else
                lm="logs not copied" lm3=$web
                case ${cdead:-} in
                    errors | pending | unchecked | running | changed)
                        put "$d/logs.want" 0 || say "logs.want not written"
                        ;;
                esac
                case ${cdead:-} in
                    errors | pending) lm2="card has errors, logs kept" ;;
                    unchecked | running) lm2="card not checked, logs kept" ;;
                    changed) lm2="card changed, try again" ;;
                    none) lm2="no card" ;;
                    protected) lm2="card read only: write protected" ;;
                    *)
                        lm= lm3=
                        [ -z "${dcard:-}" ] || lm=$web
                        ;;
                esac
            fi
            ;;
    esac
    { read -r a; read -r b; read -r c; } << EOF
$(fix_words)
EOF
    echo $blv 2> /dev/null > "$bl"
    dead_mark deadend crash
    card_close 30 deadend:crash
    if [ $fam = mt8590 ] && [ -n "$dlm" ]; then
        dlm_watch "${3:-start failed}" "${2:-}" "$lm" "$cnm" "$lm2" "$lm3"
    else
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "${3:-start failed}" \
            ${2:+"$2"} "$a" ${b:+"$b"} ${c:+"$c"} ${lm:+"$lm"} ${lm2:+"$lm2"} ${lm3:+"$lm3"}
    fi
    quit "${1:-crash net}" off
}

dead_logs() {
    local x m y c=$asd o w= ty= mk=$r/usr/libexec/funeos-logmask.sed own=
    if [ "$1" != held ] && [ $fam != x1600 ] && ! lun_set && ! sd_rw "$c" && mt_card dead; then
        c=$cmnt
        [ "$c" = "$asd" ] || own=1
    fi
    o=$c/funeos-logs
    while read -r x m y x; do
        [ "$m" = "$c" ] && ty=$y
    done < "$r/proc/mounts"
    if lun_set; then
        w="the card is in use by USB"
    elif ! sd_rw "$c"; then
        w="the card is not mounted read write"
    elif card_loose; then
        w="the card is not checked"
    elif [ "$ty" != vfat ] && [ "$ty" != exfat ]; then
        w="the card is $ty, not vfat or exfat"
    fi
    dcard=${w:+1}
    if [ -z "$w" ] && [ ! -s "$mk" ]; then
        w="no log mask"
    elif [ -z "$w" ] && [ $hung != 0 ]; then
        w="a bounded call left running"
    fi
    if [ -z "$w" ] && ! bounded_for 60 sh "$r/usr/libexec/funeos-datafw" logs "$o"; then
        w="datafw logs failed"
    fi
    if [ -n "$own" ]; then
        bounded "$r/bin/umount" "$c" || say "dead end card $c not unmounted"
    fi
    if [ -n "$w" ]; then
        say "dead end logs not copied, $w"
        return 1
    fi
    say "dead end logs copied to funeos-logs"
}

cardfw_marker() {
    local m=$d/cardfw.restore l=
    [ $fam = x1600 ] && [ -n "$build" ] && [ -f "$m" ] && [ ! -L "$m" ] || return 1
    read -r l 2> /dev/null < "$m"
    [ "${l##* }" = "$build" ] && [ -f "$r/usr/libexec/funeos-cardfw" ] || return 1
    [ "$(find "$m" -maxdepth 0 -type f -user "$(id -u)" -perm 600 2> /dev/null)" = "$m" ]
}

named() {
    local a
    case $1 in '' | *[!0-9]*) return 1 ;; esac
    grep -qE '^Uid:[[:space:]]+0[[:space:]]+0[[:space:]]+0[[:space:]]+0[[:space:]]*$' "$pr/$1/status" 2> /dev/null ||
        return 1
    a=$(tr '\0' ' ' 2> /dev/null < "$pr/$1/cmdline")
    set -f
    set -- "$2" $a
    set +f
    case ${2:-} in "$1" | */"$1") return 0 ;; esac
    case ${3:-} in "$1" | */"$1") return 0 ;; esac
    return 1
}

cardfw_live() {
    named "$(cat "$t/funeos.cardfw.run/pid" 2> /dev/null)" funeos-cardfw
}

sd_rw() {
    local x m y o z= p=${1:-$sd}
    while read -r x m y o x; do
        [ "$m" = "$p" ] && z=$o
    done < "$r/proc/mounts"
    case ,$z, in *,rw,*) return 0 ;; esac
    return 1
}

umtprd_is() {
    tr '\0' '\n' 2> /dev/null < "$pr/$1/cmdline" | {
        IFS= read -r a
        [ "$a" = "$r/usr/bin/umtprd" ]
    }
}

umtprd_on() {
    local p x
    p=
    [ -r "$t/funeos-mtp/umtprd.pid" ] && read -r p x < "$t/funeos-mtp/umtprd.pid"
    case $p in '' | *[!0-9]*) return 1 ;; esac
    umtprd_is "$p"
}

cardfw_mark() {
    local x
    [ ! -d "$t/funeos.cardfw.run" ] && cardfw_marker || return 0
    [ -e "$t/funeos.home" ] || [ -e "$t/funeos.late" ] || return 0
    [ -e "$t/funeos.scanned" ] || [ -e "$t/funeos.healthy" ] || return 0
    sd_rw || return 0
    x=
    read -r x 2> /dev/null < "$lun"
    [ -z "$x" ] || return 0
    ! umtprd_on || return 0
    [ ! -e "$t/funeos.fatfix" ] && [ ! -e "$t/funeos.fatck" ] && [ ! -e "$t/funeos.mkfs" ] || return 0
    ! pending || return 0
    mkdir "$t/funeos.cardfw.run" 2> /dev/null || return 0
    (
        setsid -- nice -n 19 sh "$r/usr/libexec/funeos-cardfw" restore "$build" < /dev/null >> "$log" 2>&1 3>&- &
        echo $! > "$t/funeos.cardfw.run/pid"
    )
}

cardfw_net() {
    local i=0 o=$t/funeos.cardfw.out
    cardfw_marker || return 0
    card
    while cardfw_live && [ $i -lt 300 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    ! cardfw_live && cardfw_marker || return 0
    true > "$o"
    bounded_run 60 say "$o" : sh "$r/usr/libexec/funeos-cardfw" restore "$build"
    cat "$o" >> "$log" 2> /dev/null
}

kept_k() {
    local o=$t/funeos.cardfw.kept rc=0 l w n
    ktwin=
    [ -f "$r/usr/libexec/funeos-cardfw" ] && [ -n "$build" ] || return 1
    true > "$o"
    bounded_run 60 say "$o" : sh "$r/usr/libexec/funeos-cardfw" -c "$1" kept "$board" "$build" || rc=$?
    if [ $rc = 3 ]; then
        while read -r l w n; do
            [ "$l $w" = "cardfw: twin" ] || continue
            case $n in "$board".upt.*.bak) ;; *) continue ;; esac
            case ${n#"$board".upt.} in *[!A-Za-z0-9._+-]*) continue ;; esac
            ktwin=$n
        done < "$o"
        return 1
    fi
    [ $rc = 0 ] || return 1
    kept=1
}

fixing() {
    local f c
    for f in "$pr"/[0-9]*/cmdline; do
        c=$(tr '\0' ' ' 2>/dev/null < "$f")
        case "$c" in "/usr/bin/funeos-fatck --repair "*) return 0 ;; esac
    done
    return 1
}

pending() {
    local x
    [ -e "$d/fatfix.pend" ] || return 1
    if ! x=$(cat "$d/fatfix.pend" 2> /dev/null); then
        [ $pendsaid = 1 ] || say "fatfix.pend not read, kept as a pending repair"
        pendsaid=1
        return 0
    fi
    [ -n "$x" ]
}

on_host() {
    case $(readlink "$r/sys/block/$1" 2> /dev/null) in */"$chost"/*) return 0 ;; esac
    return 1
}

card_disk() {
    local b
    [ -n "$chost" ] || { echo mmcblk0; return 0; }
    for b in "$r"/sys/block/mmcblk*; do
        b=${b##*/}
        case $b in *boot* | *rpmb) continue ;; esac
        on_host "$b" && { echo "$b"; return 0; }
    done
    return 1
}

fix_card() {
    local part vol start x src rc p
    [ -e "$t/funeos.fatfix.want" ] || return 0
    read -r part vol start x 2>/dev/null < "$t/funeos.fatfix.want"
    rm -f "$t/funeos.fatfix.want"
    case $part in "$blk"/mmcblk[0-9]*) ;; *) return 0 ;; esac
    x=${part#"$blk"/mmcblk}
    case $x in *[!0-9p]* | *p | *p*p*) return 0 ;; esac
    if [ -n "$chost" ]; then
        on_host "mmcblk${x%p*}" || { say "card repair $part is not on $chost, not run"; return 0; }
    fi
    case $start in ''|*[!0-9]*) return 0 ;; esac
    [ -e "$r$part" ] || return 0
    while read -r src x; do
        [ "$src" = "$part" ] && return 0
    done < "$r/proc/mounts"
    writer_bump
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "checking the card, keep it in"
    echo $blv 2> /dev/null > "$bl"
    rc=0
    cnt=1
    bounded_for 100 "$r/usr/bin/funeos-fatck" --repair --claim "$r$part" --vol "$vol" --start "$start" \
        --out "$d/fatfix.out" --log "$d/fatfix.log" --pend "$d/fatfix.pend" --side "$d" --bound 90000 || rc=$?
    say "card repair $part exit $rc"
    p=$bleft
    case ${1:-} in
        cut | off) ;;
        *)
            rfix=$p rfixd=$part rfixv=$vol
            return 0
            ;;
    esac
    [ -n "$p" ] || return 0
    fix_cut "$p" "$part" "$vol"
}

rfix_term() {
    local p=$rfix
    rfix=
    [ -n "$p" ] && [ ! -e "$t/funeos.fatfix.want" ] && named "$p" funeos-fatck || return 0
    fix_cut "$p" "$rfixd" "$rfixv"
}

fix_cut() {
    local p=$1 part=$2 vol=$3 i a b st x rc w
    put "$d/fatfix.cut" "$vol" || say "card repair $part cut record not written"
    say "card repair $part cut after its 100 s bound"
    st=Z
    read -r a b st x 2>/dev/null < "/proc/$p/stat"
    w="ended at its bound"
    if [ "$st" != Z ]; then
        w="stopped by TERM"
        kill -TERM "$p" 2> /dev/null
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "checking the card, keep it in"
        echo $blv 2> /dev/null > "$bl"
    fi
    i=0
    while read -r a b st x 2>/dev/null < "/proc/$p/stat" && [ "$st" != Z ]; do
        if [ $i -ge 600 ]; then
            say "card repair $part still running 120 s after TERM"
            i=
            break
        fi
        [ $((i % 5)) = 0 ] && wd_feed
        [ $i != 10 ] || count_on "$p"
        sleep 0.2
        i=$((i + 1))
    done
    count_off
    if [ -n "$i" ]; then
        rc=0
        wait "$p" || rc=$?
        say "card repair $part $w, exit $rc"
    fi
    bounded sync || say "card repair $part, card not synced"
}

writer_bump() {
    local x=
    read -r x 2>/dev/null < "$d/sd.writer"
    case $x in ''|*[!0-9]*) x=0 ;; esac
    new600 "$d/sd.writer.tmp" $((x + 1)) && mv -f "$d/sd.writer.tmp" "$d/sd.writer" && sync
}

sd_strays() {
    local x m i p
    for p in "$sd".out.*; do
        [ -d "$p" ] && [ ! -L "$p" ] || continue
        i=1
        while [ -e "$d/sdmnt-stray.$i" ] || [ -L "$d/sdmnt-stray.$i" ]; do
            i=$((i + 1))
        done
        rmdir "$p" 2> /dev/null && continue
        if mv "$p" "$d/sdmnt-stray.$i" 2>> "$log"; then
            chmod -R go-w "$d/sdmnt-stray.$i" 2> /dev/null
            say "$p moved to $d/sdmnt-stray.$i"
        else
            say "$p not moved"
        fi
    done
    [ -e "$sd" ] || [ -L "$sd" ] || return 0
    while read -r x m x; do
        case $m in "$sd" | "$sd"/*) return 0 ;; esac
    done < "$r/proc/mounts"
    [ -d "$sd" ] && [ ! -L "$sd" ] && [ -z "$(ls -A "$sd" 2>/dev/null)" ] && return 0
    i=1
    while [ -e "$d/sdmnt-stray.$i" ] || [ -L "$d/sdmnt-stray.$i" ]; do
        i=$((i + 1))
    done
    if mv "$sd" "$d/sdmnt-stray.$i" 2>> "$log"; then
        [ -L "$d/sdmnt-stray.$i" ] || chmod -R go-w "$d/sdmnt-stray.$i" 2> /dev/null
        say "card mount point $sd not empty, moved to $d/sdmnt-stray.$i"
    else
        say "card mount point $sd not empty, not moved"
    fi
}

fmtpend() {
    local cid= rc=0
    [ -e "$d/format.pend" ] || return 0
    read -r cid 2> /dev/null < "$r/sys/block/$1/device/cid"
    [ -n "$cid" ] || return 0
    bounded "$r/usr/bin/funeos-fatck" --fmtpend "$d/format.pend" --dev "$r$blk/$2" --cid "$cid" || rc=$?
    case $rc in
        0) ;;
        9) say "card $2 format not finished, left to funeos" ;;
        *) say "card $2 format record not read, funeos-fatck --fmtpend exit $rc, left to funeos" ;;
    esac
    return $rc
}

card_layout() {
    local rc f e n=${2:-1} lfs
    lty=
    lnode=
    lrec=
    while :; do
        rc=0
        f=
        e=
        layout_run "$r$blk/$1" "$d" bounded sh -c 'o=$1; shift; "$@" > "$o" 2>&1' sh "$t/funeos.layout" \
            "$r/usr/bin/funeos-fatck" || rc=$?
        if [ $rc = 0 ]; then
            layout_line "$t/funeos.layout" "$1" && f=$lfs
        else
            read -r e 2> /dev/null < "$t/funeos.layout"
        fi
        rm -f "$t/funeos.layout"
        n=$((n - 1))
        case $rc:$hung:$e in 1:0:*"partition table not listed"*) [ $n -gt 0 ] || break ;; *) break ;; esac
        say "card $1 layout not read, $e, read again in 1 s"
        sleep 1
    done
    case $f in
        fat12 | fat16 | fat32) lty=vfat ;;
        exfat) lty=exfat ;;
        none) ;;
        *)
            lnode=
            say "card $1 layout not read, funeos-fatck --layout exit $rc${e:+, $e}"
            return 1
            ;;
    esac
}

card() {
    local dev m x c rc i ro= cid= lty lnode lrec
    local cans=sound ccls crep cwhy ckey cscale
    cdead=
    [ -e "$t/funeos.mkfs" ] && return 0
    [ -e "$t/funeos.fatck" ] && return 0
    [ "$1" != force ] && [ -e "$t/funeos.fatfix" ] && return 0
    x=
    read -r x 2>/dev/null < "$lun"
    [ -z "$x" ] || return 0
    sd_strays
    while read -r x m x; do
        [ "$m" = "$sd" ] || continue
        [ "$1" = force ] && { ! sd_rw || card_loose; } && [ $hung = 0 ] && runmount &&
            rm -f "$t/funeos-rescue.card" || return 0
    done < "$r/proc/mounts"
    if ! c=$(card_disk) || [ ! -e "$r/dev/$c" ]; then
        cdead=none
        return 0
    fi
    [ $hung = 0 ] || return 0
    card_layout "$c" 3 || return 0
    if [ "$lnode" = - ]; then
        say "card $c has no fat or exfat volume"
        cdead=none
        return 0
    fi
    dev=$r/dev/$lnode
    [ -e "$dev" ] || return 0
    x=
    read -r x 2>/dev/null < "$r/sys/block/$c/ro"
    read -r cid 2> /dev/null < "$r/sys/block/$c/device/cid"
    if [ "$1" != force ] && [ -n "$lty" ] && [ "$x" != 1 ]; then
        rc=0
        bounded "$r/usr/bin/funeos-fatck" --probe "$dev" --record "$d/fatcheck.vol" --pend "$d/fatfix.pend" || rc=$?
        [ $hung = 0 ] || return 0
        if [ $rc = 5 ]; then
            say "card $dev needs a check, left to funeos"
            return 0
        elif [ $rc != 0 ]; then
            say "card $dev not probed, funeos-fatck --probe exit $rc, left to funeos"
            return 0
        fi
    fi
    if ! fmtpend "$c" "$lnode"; then
        return 0
    fi
    if [ "$1" = force ]; then
        i=0
        while fixing && [ $i -lt 650 ]; do
            sleep 0.2
            i=$((i + 1))
        done
        if [ -n "$lty" ] && [ "$x" != 1 ]; then
            card_sound "$dev" "$d" card_try card_wait "" || ro=1
            cdead=$cans
            [ $hung = 0 ] || return 0
        elif [ "$x" = 1 ]; then
            cdead=protected
        fi
    fi
    card_mount "$dev" "$lty" ${ro:+ro} || return 0
    [ "$1" = force ] || [ "$x" = 1 ] || card_mark "$dev" "$sd" "$cid" card_try
    return 0
}

card_mount() {
    local o= f=card.opts
    rm -f "$t/funeos.cardrw"
    mkdir -p "$sd"
    chmod 755 "$sd"
    if [ -L "$sd" ] || [ ! -d "$sd" ] || [ -n "$(ls -A "$sd" 2>/dev/null)" ]; then
        say "card mount point $sd not empty, not mounted"
        return 2
    fi
    if [ -z "$2" ]; then
        say "card $1 not mounted, no file system"
        return 1
    fi
    [ "$2" != vfat ] || f=vfat.opts
    read -r o 2>/dev/null < "$r/etc/funeos/$f"
    if [ -z "$o" ]; then
        say "card $1 not mounted, no $f"
        return 1
    fi
    if [ "${3:-}" = ro ]; then
        o=$o,ro
    fi
    [ $hung = 0 ] && bounded "$r/bin/mount" -t "$2" -o "$o" "$1" "$sd" && return 0
    say "card $1 not mounted"
    return 1
}

bounded() {
    bounded_for 10 "$@"
}

count_on() {
    "$r/usr/bin/funeos-fbmsg" --count "$1" 2 "$r/usr/share/funeos/fonts/selawk.ttf" 3>&- < /dev/null >> "$log" 2>&1 &
    cpid=$!
}

count_off() {
    local i=0 a b st x c=
    [ -n "$cpid" ] || return 0
    read -r c 2> /dev/null < "/proc/$cpid/comm"
    [ "$c" = funeos-fbmsg ] || { cpid=; return 0; }
    kill -KILL "$cpid" 2> /dev/null
    while read -r a b st x 2>/dev/null < "/proc/$cpid/stat" && [ "$st" != Z ] && [ $i -lt 5 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    cpid=
}

bounded_for() {
    local s=$1 c=$2 p i=0 a b st x n=$cnt
    shift 2
    bleft= cnt=
    "$c" "$@" 3>&- < /dev/null >> "$log" 2>&1 &
    p=$!
    while read -r a b st x 2>/dev/null < "/proc/$p/stat" && [ "$st" != Z ]; do
        if [ $i -ge $((s * 5)) ]; then
            hung=1
            bleft=$p
            [ -z "$n" ] || count_off
            say "${c##*/} $* still running after $s s, left running"
            return 1
        fi
        [ $((i % 5)) = 0 ] && wd_feed
        [ -z "$n" ] || [ $i != 10 ] || count_on "$p"
        sleep 0.2
        i=$((i + 1))
    done
    [ -z "$n" ] || count_off
    wait "$p"
}

own_dir() {
    set -- $(ls -ldn "$t" 2> /dev/null)
    [ "$1" = drwxr-xr-x ] && [ "$3" = "$(id -u)" ] && [ "$4" = "$(id -g)" ]
}

run_dir() {
    local m= l p
    rdkeep=
    own_dir && return 0
    set -- $(ls -ldn "$t" 2> /dev/null)
    case $1:$3 in
        d*:0)
            for l in funeos-cardfw.lock funeos-datafw.lock funeos-datafw-logs.lock; do
                p=$([ ! -L "$t/$l" ] && cd "$t/$l" 2> /dev/null &&
                    [ "$(find . -maxdepth 0 -type d -user 0 2> /dev/null)" = . ] && [ -f pid ] && [ ! -L pid ] &&
                    head -c 24 pid 2> /dev/null)
                if [ -z "$p" ]; then
                    [ "$(find "$t/$l" -maxdepth 0 -type d -user 0 ! -mmin +1 2> /dev/null)" = "$t/$l" ] || continue
                    say "run dir $t is not a private directory, lock $l held with no pid, kept"
                else
                    named "$p" funeos-cardfw || named "$p" funeos || named "$p" funeos-datafw || continue
                    say "run dir $t is not a private directory, lock $l held by $p, kept"
                fi
                rdkeep=1
                return 1
            done
            ;;
    esac
    if [ -e "$t" ] || [ -L "$t" ]; then
        mv -f "$t" "$t.bad.$$" 2> /dev/null || return 1
        m=1
    fi
    mkdir -m 755 "$t" 2> /dev/null
    own_dir || return 1
    [ -z "$m" ] || say "run dir $t was not a private directory, moved to $t.bad.$$"
}

mtp_left() {
    local id s n u x i=0 p
    id=$(awk -F: '$1 == "mtp" {print $3; exit}' "$r/etc/passwd" 2> /dev/null)
    case $id in ''|0|*[!0-9]*) return 1 ;; esac
    while :; do
        p=
        for s in "$pr"/[0-9]*/status; do
            u=
            while read -r n u x; do
                [ "$n" = Uid: ] && break
                u=
            done 2> /dev/null < "$s"
            [ "$u" = "$id" ] || continue
            n=${s%/status}
            p=${n##*/}
            break
        done
        [ -n "$p" ] || return 1
        [ $i -lt 10 ] || break
        sleep 0.2
        i=$((i + 1))
    done
    mtp_pid=$p
    return 0
}

mtp_kill9() {
    local id s n u x i=0 k=1
    id=$(awk -F: '$1 == "mtp" {print $3; exit}' "$r/etc/passwd" 2> /dev/null)
    case $id in ''|0|*[!0-9]*) return 0 ;; esac
    while [ $k = 1 ] && [ $i -lt 5 ]; do
        k=0
        i=$((i + 1))
        for s in "$pr"/[0-9]*/status; do
            u=
            while read -r n u x; do
                [ "$n" = Uid: ] && break
                u=
            done 2> /dev/null < "$s"
            [ "$u" = "$id" ] || continue
            n=${s%/status}
            n=${n##*/}
            [ "$n" = "$1" ] && continue
            kill -9 "$n" 2> /dev/null && k=1 && say "mtp uid process $n killed"
        done
    done
    return 0
}

mtp_strays() {
    local p x
    if [ $fam = mt8590 ]; then
        p=
        [ -r "$t/funeos-mtp/umtprd.pid" ] && read -r p x < "$t/funeos-mtp/umtprd.pid"
        case $p in ''|*[!0-9]*) p= ;; esac
        if [ -n "$p" ] && umtprd_is "$p"; then
            kill "$p" 2> /dev/null && say "umtprd $p sent TERM"
        else
            p=
        fi
        mtp_kill9 "$p"
        mtp_left || return 0
        [ -z "$p" ] || ! kill -9 "$p" 2> /dev/null || say "umtprd $p still runs 2 s after the TERM, killed"
        ! mtp_left || say "mtp uid process $mtp_pid still runs after its kill, the card path goes on beside it"
        return 0
    fi
    mtp_kill9 ""
}

svc_live() {
    local s n st x
    for s in $(grep -lE "^Uid:[[:space:]]+(102[0-7]|10[45][0-9]|106[12])[[:space:]]" \
        "$sp"/[0-9]*/status 2> /dev/null); do
        st=
        while read -r n st x; do
            [ "$n" = State: ] && break
            st=
        done 2> /dev/null < "$s"
        [ "$st" = Z ] && continue
        n=${s%/status}
        n=${n##*/}
        kill -0 "$n" 2> /dev/null && echo "$n"
    done
}

svc_strays() {
    local n x m k i=0
    while [ $i -lt 5 ]; do
        i=$((i + 1))
        k=0
        for n in $(svc_live); do
            kill -9 "$n" 2> /dev/null && k=1 && say "svc uid process $n killed"
        done
        [ $k = 1 ] || break
    done
    i=0
    n=$(svc_live)
    while [ $i -lt 10 ] && [ -n "$n" ]; do
        i=$((i + 1))
        sleep 0.1
        n=$(svc_live)
    done
    if [ -n "$n" ]; then
        say "svc uid process" $n "left, files not swept"
        return 0
    fi
    while read -r x m x; do
        case $m in
            "$r/tmp/"* | "$r/dev/shm/"*) say "mount $m under the svc sweep dirs, files not swept"; return 0 ;;
        esac
    done < "$r/proc/mounts"
    set --
    for x in 1020:8 1040:20 1061:2; do
        i=${x%:*}
        while [ $i -lt $((${x%:*} + ${x#*:})) ]; do
            set -- "$@" -o -user $i
            i=$((i + 1))
        done
    done
    shift
    find "$r/tmp" "$r/dev/shm" -depth -mindepth 1 \( "$@" \) \
        \( -type d -exec rmdir {} \; -o ! -type d -exec rm -f {} \; \) -print 2> /dev/null | while read -r x; do
        say "svc uid file ${x#$r} removed"
    done
}

ffs_mounted() {
    local x m
    while read -r x m x; do
        [ "$m" = /dev/ffs-mtp ] && return 0
    done < "$pr/mounts"
    return 1
}

mtp_down() {
    local p x i=0
    p=
    [ -r "$t/funeos-mtp/umtprd.pid" ] && read -r p x < "$t/funeos-mtp/umtprd.pid"
    case $p in
        ''|*[!0-9]*) p= ;;
    esac
    if [ -n "$p" ] && umtprd_is "$p"; then
        kill "$p" 2> /dev/null
        while [ -d "$pr/$p" ] && [ $i -lt 10 ]; do
            sleep 0.2
            i=$((i + 1))
        done
        if [ -d "$pr/$p" ]; then
            kill -9 "$p" 2> /dev/null
            i=0
            while [ -d "$pr/$p" ] && [ $i -lt 10 ]; do
                sleep 0.2
                i=$((i + 1))
            done
        fi
        say "umtprd $p stopped"
    fi
    rm -f "$t/funeos-mtp/umtprd.pid"
    mtp_strays
    ffs_mounted && umount "$r/dev/ffs-mtp" 2> /dev/null
}

mtp_fn() {
    if [ -e "$k/configs/c.1/ffs.mtp" ]; then
        say "mtp function still linked, kept"
    elif ffs_mounted; then
        say "mtp functionfs still mounted, function kept"
    else
        [ -d "$k/functions/ffs.mtp" ] && rmdir "$k/functions/ffs.mtp" 2> /dev/null
        say "mtp function removed"
    fi
}

mtp_cut() {
    local u x
    u=
    read -r u x 2> /dev/null < "$k/UDC"
    [ -z "$u" ] || echo 2> /dev/null > "$k/UDC"
    mtp_down
    rm -f "$k/configs/c.1/ffs.mtp"
    mtp_fn
    if [ -z "$u" ]; then
        return 0
    elif echo "$u" 2> /dev/null > "$k/UDC"; then
        say "gadget restored, mtp off"
    else
        say "gadget bind failed, mtp off"
        return 1
    fi
}

adb_want() {
    local v= m= f=$d/settings.ini
    [ $fam = a105 ] && [ "$amode" != normal ] && return 0
    if [ $fam = m500 ]; then
        [ -e "$r/dev/usb-ffs/adb/ep0" ]
        return
    fi
    [ -f "$r/etc/funeos/devroot" ] && return 0
    if [ "$(find "$d" -maxdepth 0 -type d -user "$(id -u)" ! -perm /022 2> /dev/null)" = "$d" ] &&
        [ "$(find "$f" -maxdepth 0 -type f -user "$(id -u)" ! -perm /022 2> /dev/null)" = "$f" ]; then
        v=$(sed -n 's/^[[:space:]]*usbDebug[[:space:]]*=[[:space:]]*//p' "$f" 2> /dev/null | tail -n 1 | tr -d '\r' |
            sed 's/[[:space:]]*$//')
    fi
    [ -n "$v" ] || [ "$d" != "$t/data" ] || v=$adbk
    case $v in
        on) adbk=on; return 0 ;;
        off) adbk=off; return 1 ;;
    esac
    read -r m 2> /dev/null < "$r/etc/funeos/testkey"
    [ "$m" = 1 ]
}

lun_set() {
    local f=
    read -r f 2> /dev/null < "$lun"
    [ -n "$f" ]
}

adbs() { [ ! -x "$as" ] || "$as" "$1" < /dev/null >> "$log" 2>&1 3<&-; }

adbd_run() {
    local f c
    for f in "$pr"/[0-9]*/comm; do
        c=
        read -r c 2> /dev/null < "$f"
        case $c in
            adbd | adbserver.sh) ;;
            *) continue ;;
        esac
        [ -z "$r" ] && return 0
        tr '\0' '\n' 2> /dev/null < "${f%/comm}/cmdline" | grep -qsF "$r/" && return 0
    done
    return 1
}

adb_part() {
    [ -e "$k/functions/ffs.adb" ] || [ -L "$k/configs/c.1/ffs.adb" ] || [ -e "$r/dev/usb-ffs/adb/ep0" ] || adbd_run
}

adb_up() { [ -d "$k/functions/ffs.adb" ] && [ -e "$r/dev/usb-ffs/adb/ep1" ]; }

bound() {
    local u x
    read -r u x 2> /dev/null < "$k/UDC"
    [ -n "$u" ]
}

hostcfg() {
    local s=
    read -r s 2> /dev/null < "$r/sys/class/udc/$1/state"
    [ "$s" = configured ] || [ "$s" = suspended ]
}

udc_up() {
    local i=0 e=$r/dev/usb-ffs/adb/ep1
    while ! bound && [ $i -lt 25 ]; do
        [ "$1" = hook ] || { [ "$1" = ep1 ] && [ -L "$k/configs/c.1/ffs.adb" ] && [ ! -e "$e" ]; } || break
        sleep 0.2
        i=$((i + 1))
    done
    if bound; then
        say "gadget restored${3:-}"
    elif [ "$1" = hook ]; then
        say "gadget not bound, adbd did not bind${3:-}"
    elif [ -L "$k/configs/c.1/ffs.adb" ] && [ ! -e "$e" ]; then
        say "gadget not bound, adb function not up${3:-}"
    elif [ -n "$2" ] && { echo "$2" 2> /dev/null > "$k/UDC" || { [ -L "$k/configs/c.1/ffs.adb" ] && bound; }; }; then
        say "gadget restored${3:-}"
    else
        say "gadget bind failed${3:-}"
        return 1
    fi
}

ids_v1() {
    local s=
    echo 0x18d1 > "$k/idVendor"
    echo 0xd002 > "$k/idProduct"
    echo 0 > "$k/bDeviceClass"
    echo 0 > "$k/bDeviceSubClass"
    echo 0 > "$k/bDeviceProtocol"
    read -r s 2> /dev/null < "$k/strings/0x409/manufacturer"
    [ "$s" = fune ] || echo fune > "$k/strings/0x409/manufacturer"
    s=
    read -r s 2> /dev/null < "$k/strings/0x409/product"
    [ "$s" = "$dname" ] || echo "$dname" > "$k/strings/0x409/product"
}

ncm_down() {
    local nif= x
    read -r nif x 2> /dev/null < "${1:-$k/functions/ncm.usb0/ifname}"
    if [ -n "$nif" ] && [ -e "$r/sys/class/net/$nif" ]; then
        "$r/bin/busybox" ip addr flush dev "$nif" < /dev/null > /dev/null 2>&1 || say "usb net $nif address not flushed"
        "$r/bin/busybox" ip link set "$nif" down < /dev/null > /dev/null 2>&1 || say "usb net $nif not set down"
    fi
}

uac_in() { [ -n "$uacfn" ] && [ -e "$k/configs/c.1/$uacfn" ]; }

base_gadget() {
    local u x a=${1:-} f=${2:-} w=${3:-} up=0 how=ep1 m=$k/functions/mass_storage.0 c=$k/configs/c.1
    read -r u x 2>/dev/null < "$k/UDC"
    [ -n "$u" ] && up=1
    ncm_down
    [ "$a" = adb ] && [ $kick = 1 ] && [ $up = 1 ] && [ -L "$c/ffs.adb" ] && hostcfg "$u" && how=hook
    [ -n "$u" ] || u=$(ls "$r/sys/class/udc" 2>/dev/null | head -n 1)
    if [ ! -d "$m" ] && mkdir "$m" 2> /dev/null; then
        echo 1 2> /dev/null > "$m/lun.0/removable"
        echo 0 2> /dev/null > "$m/lun.0/ro"
    fi
    [ ! -e "$inq" ] || printf 'fune    %-16s    ' "$dname" 2> /dev/null > "$inq"
    if [ $up = 1 ] && [ -e "$c/mass_storage.0" ] && ! uac_in && [ ! -e "$c/ffs.mtp" ] &&
        [ ! -e "$c/ncm.usb0" ] &&
        { { [ "$a" = adb ] && [ -L "$c/ffs.adb" ]; } || { [ "$a" != adb ] && [ ! -L "$c/ffs.adb" ]; }; }; then
        [ -z "$f" ] || echo "$f" 2> /dev/null > "$m/lun.0/file"
        return 0
    fi
    [ -e "$c/mass_storage.0" ] || ln -s "$m" "$c/mass_storage.0" 2> /dev/null
    ids_v1 2> /dev/null
    set --
    uac_in && set -- "$c/$uacfn"
    [ -e "$c/ncm.usb0" ] && set -- "$@" "$c/ncm.usb0"
    [ "$a" = adb ] || { [ -L "$c/ffs.adb" ] && set -- "$@" "$c/ffs.adb"; }
    [ -e "$c/ffs.mtp" ] && set -- "$@" "$c/ffs.mtp"
    if [ $# -gt 0 ]; then
        rm -f "$@"
    elif [ $up = 1 ]; then
        echo 2> /dev/null > "$k/UDC"
    fi
    [ -z "$f" ] || echo "$f" 2> /dev/null > "$m/lun.0/file"
    udc_up $how "$u" "$w"
}

gadget_off() {
    local u x mtp=0 e
    [ -d "$k/configs/c.1" ] || adbs gadget
    if lun_set && bound; then
        ! adb_part || say "adb off waits for the export to end"
        return 0
    fi
    if adb_part || [ $fam = ap80 ]; then
        adbs off
        e=$?
        [ $e = 0 ] || say "adb off failed, exit $e, adb parts left"
    fi
    if lun_set; then
        base_gadget - "" ", adb off"
        return 0
    fi
    read -r u x 2>/dev/null < "$k/UDC"
    if [ -n "$u" ] && [ -e "$k/configs/c.1/mass_storage.0" ] && ! uac_in &&
        [ ! -e "$k/configs/c.1/ffs.mtp" ] && [ ! -e "$k/configs/c.1/ncm.usb0" ] &&
        [ ! -L "$k/configs/c.1/ffs.adb" ]; then
        return 0
    fi
    [ -e "$k/configs/c.1/ffs.mtp" ] || [ -d "$k/functions/ffs.mtp" ] || [ -e "$t/funeos-mtp/umtprd.pid" ] && mtp=1
    [ $mtp = 1 ] && mtp_down
    base_gadget - "" ", adb off"
    [ $mtp = 1 ] && mtp_fn
}

gadget_v1() {
    local u x i=0 w=0 mtp=0 up=0 fresh=0 how=ep1 c=$k/configs/c.1 e
    ncm_down
    if ! adb_want; then
        gadget_off
        return 0
    fi
    if ! adb_up && [ -d "$k/functions/ffs.adb" ] && adbd_run; then
        while ! adb_up && [ $w -lt 25 ]; do
            sleep 0.2
            w=$((w + 1))
        done
        adb_up || say "adb function not up in 5 s, adbd running"
    fi
    if [ $w = 0 ] && ! adb_up; then
        adbs on
        e=$?
        [ $e = 0 ] || say "adb on failed, exit $e"
    fi
    if [ ! -d "$k/functions/ffs.adb" ]; then
        say "gadget not restored, no adb function"
        return 0
    fi
    [ -e "$c/ffs.mtp" ] || [ -d "$k/functions/ffs.mtp" ] || [ -e "$t/funeos-mtp/umtprd.pid" ] && mtp=1
    read -r u x 2>/dev/null < "$k/UDC"
    while [ -z "$u" ] && [ $mtp = 0 ] && [ $i -lt 25 ]; do
        sleep 0.2
        i=$((i + 1))
        read -r u x 2>/dev/null < "$k/UDC"
    done
    [ $i = 0 ] || how=now
    [ -n "$u" ] && ! uac_in && [ ! -e "$c/ncm.usb0" ] && [ $mtp = 0 ] &&
        { [ -e "$c/ffs.adb" ] || lun_set; } && return 0
    [ -n "$u" ] && up=1
    [ $kick = 1 ] && [ $up = 1 ] && [ -L "$c/ffs.adb" ] && hostcfg "$u" && how=hook
    [ -n "$u" ] || u=$(ls "$r/sys/class/udc" 2>/dev/null | head -n 1)
    if [ ! -e "$c/ffs.adb" ]; then
        ln -s "$k/functions/ffs.adb" "$c/ffs.adb"
        fresh=$up
    fi
    ids_v1
    [ $mtp = 1 ] && mtp_down
    set --
    uac_in && set -- "$c/$uacfn"
    [ -e "$c/ncm.usb0" ] && set -- "$@" "$c/ncm.usb0"
    lun_set || { [ -e "$c/mass_storage.0" ] && set -- "$@" "$c/mass_storage.0"; }
    [ -e "$c/ffs.mtp" ] && set -- "$@" "$c/ffs.mtp"
    if [ $# -gt 0 ]; then
        rm -f "$@"
    elif [ $up = 1 ] && { [ $mtp = 0 ] || { [ $fresh = 1 ] && bound; }; }; then
        echo 2> /dev/null > "$k/UDC"
    fi
    [ $mtp = 1 ] && mtp_fn
    udc_up $how "$u"
}

adbd_mt() {
    local e
    [ -z "$r" ] || return 0
    if [ "$1" = mass_storage ]; then
        adbs off
    else
        adbs on
    fi
    e=$?
    [ $e = 0 ] || say "funeos-adb for $1 failed, exit $e"
}

gadget_mt() {
    local v= p= f= s= e= l= x= w= a b= m= fn=mass_storage,adb bw=
    read -r v 2> /dev/null < "$g/idVendor"
    read -r p 2> /dev/null < "$g/idProduct"
    read -r f 2> /dev/null < "$g/functions"
    read -r s 2> /dev/null < "$g/iSerial"
    read -r e 2> /dev/null < "$g/enable"
    read -r m 2> /dev/null < "$g/MaxPower"
    set -f
    for a in $(cat "$r/proc/cmdline" 2> /dev/null); do
        case $a in androidboot.serialno=*) x=${a#*=} ;; esac
    done
    set +f
    x=${x#"${x%????}"}
    case $x in *[!0-9A-Za-z]* | '') x=dev ;; esac
    x=fune_${board}_$x
    ncm_down "$r/sys/module/funeos_ncm/parameters/ifname"
    if [ -z "$r" ]; then
        bw=$bcd
        [ -z "$bw" ] || read -r b 2> /dev/null < "$g/bcdDevice"
        adb_want || fn=mass_storage
    fi
    if [ "$v $p $f $s $e $b $m" = "18d1 d002 $fn $x 1 $bw 500" ]; then
        adbd_mt $fn
        return 0
    fi
    read -r l 2> /dev/null < "$lun"
    if [ -n "$l" ] && [ "$e" = 1 ]; then
        say "gadget kept, usb storage exported"
        [ $fn != mass_storage ] || adbd_mt $fn
        return 0
    fi
    if ! echo 0 2> /dev/null > "$g/enable"; then
        say "gadget not restored, enable not written"
        [ $fn != mass_storage ] || adbd_mt $fn
        return 1
    fi
    [ ! -d "$r/sys/module/funeos_uac" ] || "$r/sbin/rmmod" funeos_uac 2> /dev/null || say "usb audio guard not removed"
    echo 18d1 2> /dev/null > "$g/idVendor" || w="$w idVendor"
    echo d002 2> /dev/null > "$g/idProduct" || w="$w idProduct"
    [ -z "$bw" ] || echo $bw 2> /dev/null > "$g/bcdDevice" || w="$w bcdDevice"
    echo $fn 2> /dev/null > "$g/functions" || w="$w functions"
    echo 0 2> /dev/null > "$g/bDeviceClass" || w="$w bDeviceClass"
    echo 0 2> /dev/null > "$g/bDeviceSubClass" || w="$w bDeviceSubClass"
    echo 0 2> /dev/null > "$g/bDeviceProtocol" || w="$w bDeviceProtocol"
    echo fune 2> /dev/null > "$g/iManufacturer" || w="$w iManufacturer"
    echo "$dname" 2> /dev/null > "$g/iProduct" || w="$w iProduct"
    echo "$x" 2> /dev/null > "$g/iSerial" || w="$w iSerial"
    echo 500 2> /dev/null > "$g/MaxPower" || say "gadget max power 500 not written"
    [ $fn != mass_storage ] || adbd_mt $fn
    if [ -n "$w" ] && [ $fn = mass_storage ]; then
        echo 0 2> /dev/null > "$g/enable"
        say "gadget not restored, not written:$w, left disabled"
        return 1
    fi
    sleep 1
    if ! echo 1 2> /dev/null > "$g/enable"; then
        say "gadget not restored, enable not written"
        return 1
    fi
    if [ -n "$w" ]; then
        say "gadget not restored, not written:$w"
    else
        say "gadget restored"
    fi
    [ $fn = mass_storage ] || adbd_mt $fn
    [ -z "$w" ]
}

port_device() {
    local w= p=$r/sys/devices/platform/tcs1421/tcs1421_cfg m=$r/sys/devices/platform/mt_usb/mode
    if [ $fam = mt8590 ]; then
        read -r w 2> /dev/null < "$r/sys/class/switch/otg_state/state"
        [ "$w" = 1 ] || return 0
        echo 0 2> /dev/null > "$m" && echo 1 2> /dev/null > "$m" && say "usb port back from host" ||
            say "usb port left as host, mode not written"
    elif [ -e "$p" ]; then
        read -r w 2> /dev/null < "$p"
        [ "$w" = Source ] || return 0
        echo Sink 2> /dev/null > "$p" && say "usb port back from host" || say "usb port left as host, Sink not written"
    fi
}

gadget() {
    local fn=mass_storage,adb a=on
    port_device
    if [ $fam = mt8590 ]; then
        rm -f "$t/start.ok"
        if mtp_left; then
            say "gadget left as it is while mtp uid process $mtp_pid runs, the player switches it"
            true > "$t/start.ok" || say "start mark not written"
        else
            gadget_mt && { true > "$t/start.ok" || say "gadget restored, start mark not written"; }
        fi
        return 0
    fi
    [ $cfs = 1 ] && { gadget_v1; return 0; }
    [ -w "$g/functions" ] || return 0
    adb_want || { fn=mass_storage; a=off; }
    if lun_set && [ "$(cat "$g/enable" 2> /dev/null)" = 1 ]; then
        say "gadget kept, usb storage exported"
        adbs $a
        return 0
    fi
    case $(cat "$g/functions") in
        *uac_sa*) ;;
        *adb*) [ $a = off ] || [ "$(cat "$g/enable" 2>/dev/null)" = 0 ] || { adbs on; return 0; } ;;
        *) [ $a = on ] || [ "$(cat "$g/enable" 2>/dev/null)" = 0 ] || { adbs off; return 0; } ;;
    esac
    echo 0 > "$g/enable"
    echo 18d1 > "$g/idVendor"
    echo d002 > "$g/idProduct"
    echo $fn > "$g/functions"
    echo 0 > "$g/bDeviceClass"
    echo 0 > "$g/bDeviceSubClass"
    echo 0 > "$g/bDeviceProtocol"
    echo fune > "$g/iManufacturer"
    echo "$dname" > "$g/iProduct"
    [ -e "$g/f_mass_storage/inquiry_string" ] && printf 'fune    %-16s    ' "$dname" > "$g/f_mass_storage/inquiry_string"
    echo 1 > "$g/enable"
    say "gadget restored"
    adbs $a
}

watch() {
    local last= polls=0 limit=10 l seq rc a b s p x pw= dn=0 dk=0
    killed=0
    dkill=0
    while alive_child "$child"; do
        poll
        rc=$?
        pm_ship
        klog_on
        taint_check
        marks
        [ $asked = 1 ] || on_req
        [ $rc = 1 ] || continue
        seq=
        [ -r "$t/funeos.hb" ] && read -r seq < "$t/funeos.hb"
        if [ -n "$seq" ] && [ "$seq" != "$last" ]; then
            last=$seq
            polls=0
            limit=5
            dn=0
            pw=
            [ $fam = a105 ] && [ $hbs = 0 ] && say "first heartbeat"
            hbs=1
            wd_feed
            [ $fam = a105 ] && [ $refilled = 0 ] && [ ! -e "$t/funeos.refilled" ] && [ ! -e "$t/funeos.poweroff" ] && [ $(($(cs) - st)) -ge 6000 ] && abrefill
        else
            polls=$((polls + 1))
            main_task
            if [ "$ms" = D ] && [ "$mw" = "$pw" ]; then
                dn=$((dn + 1))
            elif [ "$ms" = D ]; then
                dn=1
            else
                dn=0
            fi
            pw=$mw
            [ $polls != 2 ] || [ $hbs = 0 ] || hang_near
        fi
        l=$limit
        if [ -e "$t/funeos.poweroff" ] || [ -e "$t/funeos.recovery" ] || [ -e "$t/funeos.reboot" ]; then
            l=15
            [ $polls = 0 ] || wd_feed
        fi
        if [ $polls -ge $l ]; then
            lp_quiet
            hang_dump
            say "no heartbeat for $polls polls, killing $child"
            dk=0
            [ "$ms" = D ] && dk=1
            [ $dk = 1 ] || hang_ask
            "$r/bin/kill" -9 "$child"
            killed=1
            [ $dk = 1 ] && [ $dn -ge 3 ] && dkill=1
            sleep 2
            [ $dk = 1 ] && main_task && [ "$ms" != Z ] && dkill=1
            charge_on "player killed"
            group_wait
            break
        fi
    done
    charge_on "player exit"
    lp_quiet
    if group; then
        say "child $child main thread gone, tasks left:$(group_states)"
        group_wait
    fi
    wait "$child"
    status=$?
    while [ $status -gt 128 ] && read -r a b s p x 2> /dev/null < "/proc/$child/stat" && [ "$p" = $$ ]; do
        wait "$child"
        status=$?
    done
    marks exit
    pm_ship
}

blank_pair() {
    local e=0
    [ "$2" = 0 ] || echo 4 > "$1" || e=3
    echo 0 > "$1" || e=$((e + 4))
    return $e
}

touch_pair() {
    local b f w=4 h=$hung rc=0 sp= ss= x
    read -r b 2> /dev/null < "$r/etc/funeos/touchfb"
    [ -n "$b" ] || return 0
    read -r sp ss 2> /dev/null < "$t/funeos.touchoff"
    for x in "$sp $ss" "$tstuck"; do
        set -- $x
        case ${1:-} in '' | *[!0-9]*) continue ;; esac
        if [ -n "${2:-}" ] && [ "$(pstart "$1")" = "$2" ]; then
            say "touch pair skipped, blank_pair $1 still running"
            return 0
        fi
    done
    tstuck=
    f=$r/sys/class/graphics/$b/blank
    [ ! -e "$t/funeos.touchoff" ] || w=0
    bounded_for 5 blank_pair "$f" $w || rc=$?
    hung=$h
    if [ -n "$bleft" ]; then
        tstuck="$bleft $(pstart "$bleft")"
        echo "$tstuck" 2> /dev/null > "$t/funeos.touchoff" || say "touch mark not written to $t/funeos.touchoff"
        return 0
    fi
    case $rc in 3 | 7) say "touch suspend not written to $f" ;; esac
    case $rc in 4 | 7) say "touch resume not written to $f" ;; esac
    rm -f "$t/funeos.touchoff"
}

jrun() {
    local rc=0 h=$hung
    [ -f "$r/usr/libexec/funeos-datafw" ] || return 0
    bounded_for 30 sh "$r/usr/libexec/funeos-datafw" journal || rc=$?
    hung=$h
    [ -z "$bleft" ] || rc=1
    case $rc in 0 | 2) ;; *) rc=1 ;; esac
    return $rc
}

data_up() {
    local x m y o z= p
    dwhy=
    p=$(readlink -f "$r/data")
    while read -r x m y o x; do
        [ "$m" = "$p" ] && { [ "$y" = ubifs ] || [ $fam = mt8590 ]; } && z=$o
    done < "$r/proc/mounts"
    case ,$z, in
        *,rw,*) return 0 ;;
        ,,) dwhy="not mounted" ;;
        *) dwhy="read only" ;;
    esac
    return 1
}

data_stop() {
    [ $fam = x1600 ] || [ $fam = ap80 ] || return 0
    data_up && return 0
    tell "data partition $dwhy, funeos not started"
    if rescue_ok; then
        resc=data rwhy="data partition $dwhy"
        return 1
    fi
    crash_dead "data partition $dwhy" "unit storage $dwhy"
}

data_mark() {
    local x m y p v=
    [ $fam = dx160 ] || return 0
    p=$(readlink -f "$r/data")
    while read -r x m y x; do
        [ "$m" = "$p" ] && read -r v 2> /dev/null < "$p/.funeos-data"
    done < "$r/proc/mounts"
    [ "$v" = dx160 ] && return 0
    tell "data mark ${v:-not found}, loader"
    run_dir && echo loader 2> /dev/null > "$t/funeos.rebootcmd" || tell "loader word not written"
    "$r/sbin/reboot"
    exit 0
}

data_on() {
    local x m y p
    p=$(readlink -f "$r/data")
    while read -r x m y x; do
        [ "$m" = "$p" ] && return 0
    done < "$r/proc/mounts"
    return 1
}

back_old() {
    local f b x
    [ -n "$build" ] && slot player.prev player.allow || return 1
    for f in player.prev player.allow; do
        b=
        [ ! -f "$d/$f" ] || read -r b x 2> /dev/null < "$d/$f"
        [ -z "$b" ] || [ "$b" = "$build" ] || return 0
    done
    return 1
}

data_setup() {
    local p dm rc glh glg
    [ "$dset" != "$d" ] || return 0
    dset=$d
    if data_stop && settle && mkdir -p "$d" &&
        { slot player.new player.gone player.job player.job.tmp player.result.tmp player.floor.tmp player.prev.next || back_old; }; then
        rc=0
        plslot 30 clean || rc=$?
        [ $rc = 0 ] || say "funeos-plslot clean exit $rc${pline:+, $pline}, the start goes on"
    fi
    dm=go-w,o-rwx
    [ -L "$d" ] || chmod go-rw "$d" 2> /dev/null
    [ -L "$d/dev" ] || chmod go-w "$d/dev" 2> /dev/null
    if devbad; then
        if [ -L "$d" ] || [ -L "$d/dev" ]; then
            devrefused ", not removed"
        elif rm -rf "$d/dev/funeos" "$d/dev/funeos-devctl" 2> /dev/null && [ ! -e "$d/dev/funeos" ] &&
            [ ! -L "$d/dev/funeos" ] && [ ! -e "$d/dev/funeos-devctl" ] && [ ! -L "$d/dev/funeos-devctl" ]; then
            devrefused ", removed"
        else
            devrefused ", not removed"
        fi
    fi
    for p in "$d"/* "$d"/.[!.]* "$d"/..?*; do
        case $p in "$d"/sdmnt-stray.* | "$d"/svc | "$d"/dev) continue ;; esac
        [ -L "$p" ] || chmod -R $dm "$p" 2> /dev/null
    done
    if [ -e "$d/dev" ] && [ ! -L "$d/dev" ]; then
        chmod $dm "$d/dev" 2> /dev/null
        for p in "$d"/dev/* "$d"/dev/.[!.]* "$d"/dev/..?*; do
            [ "$p" = "$d/dev/svc" ] || [ -L "$p" ] || [ ! -e "$p" ] || chmod -R $dm "$p" 2> /dev/null
        done
    fi
    glh=$d/dev/funeos-gl
    if [ -e "$r/usr/bin/funeos-gl" ] && [ -f "$glh" ] && [ ! -L "$glh" ] &&
        [ "$(find "$d" "$d/dev" -maxdepth 0 -type d -user "$(id -u)" ! -perm /022 2> /dev/null)" = "$d
$d/dev" ] && [ "$(find "$glh" -maxdepth 0 -user "$(id -u)" 2> /dev/null)" = "$glh" ]; then
        glg=$(sed -n 's/^gl:[^:]*:\([0-9][0-9]*\):.*/\1/p' "$r/etc/group" 2> /dev/null)
        if [ -n "$glg" ] && [ "$(find "$glh" -maxdepth 0 -perm 750 -group "$glg" 2> /dev/null)" != "$glh" ] &&
            chown "$(id -u):$glg" "$glh" 2> /dev/null && chmod 750 "$glh" 2> /dev/null; then
            say "dev gl helper group set"
        fi
    fi
}

data_pick() {
    local p=$t/data
    dok=1
    data_paths "$r/data/funeos"
    [ $fam = mt8590 ] && [ -z "$r" ] && ! data_on || return 0
    data_paths "$p"
    if [ -L "$p" ] || [ ! -d "$p" ] || [ -z "$(find "$p" -maxdepth 0 -user 0 ! -perm /077 2> /dev/null)" ]; then
        dok=0
        return 1
    fi
}

data_here() {
    local p=$t/data o=$d m=
    [ $fam = mt8590 ] && [ -z "$r" ] || return 0
    if ! data_pick; then
        if [ -e "$p" ] || [ -L "$p" ]; then
            if mv -f "$p" "$p.bad.$$" 2> /dev/null; then
                m=1
                [ -L "$p.bad.$$" ] || chmod 700 "$p.bad.$$" 2> /dev/null
            fi
        fi
        mkdir -m 700 "$p" 2> /dev/null
        if ! data_pick; then
            tell "data dir $p not usable, not started"
            dead_mark deadend data
            echo $blv 2> /dev/null > "$bl"
            bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" \
                "internal storage not ready"
            quit "data dir $p not usable"
        fi
        [ -z "$m" ] || say "data dir $p was not a private directory, moved to $p.bad.$$"
    fi
    [ "$d" = "$o" ] && return 0
    say "data dir $d"
    data_setup
}

data_mt() {
    local s= w= h=$hung
    data_on && return 0
    read -r s w 2> /dev/null < "$t/funeos-data"
    [ "$s" = format ] || return 0
    tell "internal storage $w, format"
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "preparing storage" \
        "do not turn it off"
    bounded_for 900 "$r/usr/libexec/funeos-data" format
    hung=$h
    if [ -n "$bleft" ]; then
        wait "$bleft"
        bleft=
        say "funeos-data format ended"
    fi
    data_on && return 0
    read -r s w 2> /dev/null < "$t/funeos-data"
    tell "internal storage ${w:-not read}, the format page"
}

settle() {
    local rc=0
    jrun || rc=$?
    [ $rc = 0 ] && return 0
    if rescue_ok; then
        [ -n "$resc" ] || resc=journal
        say "data dir not settled, journal rc $rc, rescue"
        return 1
    fi
    if [ $rc = 2 ]; then
        say "data dir: two copies kept, funeos starts on funeos"
        return 0
    fi
    echo $blv 2> /dev/null > "$bl"
    dead_mark deadend settle
    card_close 30 deadend:settle
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" \
        "data repair failed"
    quit "data dir not settled" off
}

hand_read() {
    local l=$1 v p=
    hent= hcls= hver= hseq= hsize= hmt= hbld= himg= hkg= hneed= hq= hb=
    case $l in
        "firmware known-good "*)
            v=${l#firmware known-good }
            case $v in *[!0-9a-f]*) return 1 ;; esac
            [ ${#v} = 32 ] || return 1
            hent=firmware hkg=$v
            return 0
            ;;
        "firmware "*)
            l=${l#firmware }
            hcls=${l%% *}
            case $hcls in signed | test | older | unsigned | unknownkey) ;; *) return 1 ;; esac
            l=${l#"$hcls" }
            ;;
        "keepk "*) l=${l#keepk } ;;
        "player "*) l=${l#player } p=1 ;;
        "quiet "*) l=${l#quiet } p=1 hq=1 ;;
        "back "*) l=${l#back } p=1 hb=1 ;;
        *) return 1 ;;
    esac
    case $l in *" "*" "*" "*" "*" "?*) ;; *) return 1 ;; esac
    hver=${l%% *}
    l=${l#* }
    hseq=${l%% *}
    l=${l#* }
    hsize=${l%% *}
    l=${l#* }
    hmt=${l%% *}
    l=${l#* }
    hbld=${l%% *}
    himg=${l#* }
    case $hver in '' | .* | -* | *..* | *[!A-Za-z0-9._+-]*) return 1 ;; esac
    case $hseq in '' | *[!0-9]* | ???????????*) return 1 ;; esac
    case $hsize$hmt in *[!0-9]*) return 1 ;; esac
    [ -n "$hsize" ] && [ -n "$hmt" ] || return 1
    if [ -n "$p" ]; then
        hneed=$hbld hbld=
        case $hneed in '' | *[!0-9]* | ?????????????*) return 1 ;; esac
    else
        case $hbld in
            -) [ -n "$hcls" ] || return 1 ;;
            *[!0-9a-f]*) return 1 ;;
            *) [ ${#hbld} = 32 ] || return 1 ;;
        esac
    fi
    case /$himg/ in //* | */../*) return 1 ;; esac
    hent=firmware
    [ -n "$hcls" ] || hent=keepk
    [ -z "$p" ] || hent=player
}

quiet_mark() {
    local l=${2#quiet } v s
    v=${l%% *}
    l=${l#* }
    s=${l%% *}
    case $v in '' | .* | -* | *..* | *[!A-Za-z0-9._+-]*) v=- ;; esac
    case $s in '' | *[!0-9]* | ???????????*) s=0 ;; esac
    say "quiet fune $v ends with no result, $1"
    rm -f "$t/funeos.quiet.tmp" && (umask 077 && echo "$1 $v $s" > "$t/funeos.quiet.tmp") &&
        mv -f "$t/funeos.quiet.tmp" "$t/funeos.quiet"
}

rescue_ok() {
    local u
    u=$(id -u)
    { [ $fam = x1600 ] || [ $fam = ap80 ] || [ $fam = mt8590 ]; } && [ -f "$rbin" ] && [ ! -L "$rbin" ] &&
        [ -x "$rbin" ] && [ "$(find "$rbin" -maxdepth 0 -type f -user "$u" 2> /dev/null)" = "$rbin" ]
}

rdone() {
    local i=0 w=30
    [ -e "$r/etc/funeos/rescue.logo" ] && w=150
    while [ ! -e "$t/funeos-rescue.done" ] && [ $i -lt $w ]; do
        sleep 0.1
        i=$((i + 1))
    done
    [ -e "$t/funeos-rescue.done" ] || say "rescue key not read after $((w / 10)) s"
}

rkey() {
    local f=$t/funeos-rescue.key x= y
    { [ $fam = x1600 ] || [ $fam = ap80 ]; } || return 0
    if [ "$1" = 1 ] && rescue_ok && [ -f "$r/etc/init.d/S12z_funeos_rescue" ]; then
        rdone
    fi
    [ -e "$f" ] || [ -L "$f" ] || return 0
    if [ "$1" = 1 ] && rescue_ok && [ "$(find "$f" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$f" ]; then
        read -r x y 2> /dev/null < "$f"
        resc=key
        [ "$x" = logo ] && rlogo=1
        say "rescue key held, ${x:-power} form"
    elif [ "$1" = 1 ] && [ "$(find "$f" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$f" ]; then
        rm -f "$f"
        say "rescue key held with no usable rescue"
        crash_dead "no rescue" "no recovery menu"
    else
        say "rescue key file not taken"
    fi
    rm -f "$f"
}

lun_clear() {
    lun_set || return 0
    echo 2> /dev/null > "$lun"
    if lun_set; then
        say "usb storage not cleared"
    else
        say "usb storage cleared"
    fi
}

sd_on() {
    local x m
    while read -r x m x; do
        [ "$m" = "$sd" ] && return 0
    done < "$r/proc/mounts"
    return 1
}

runmount() {
    sd_on || return 0
    rm -f "$t/funeos.cardrw"
    bounded "$r/bin/umount" "$sd"
    sd_on || return 0
    say "card still mounted at $sd"
    return 1
}

rescue_close() {
    local h= rc=0
    clist= ckeep=
    bleft=
    runmount || rc=$?
    [ -z "$bleft" ] || clist="card $sd umount left running after 10 s" ckeep=1
    if sd_on; then
        rm -f "$t/funeos.cardheld"
        bounded_for 10 card_held "$sd"
        if [ -n "$bleft" ]; then
            h="unread, scan left running after 10 s"
        else
            read -r h 2> /dev/null < "$t/funeos.cardheld"
        fi
        clist="$clist${clist:+; }card $sd not unmounted, held by ${h:-none}" ckeep=1
    fi
    [ -z "$ckeep" ] || say "$clist"
    card_rec rescue $rc
}

mnt_opts() {
    local x m o z=
    while read -r x m x o x; do
        [ "$m" = "$1" ] && z=,$o,
    done < "$r/proc/mounts"
    [ -n "$z" ] && echo "$z"
}

card_shut() {
    local m=$1
    "$r/bin/umount" "$m"
    mnt_opts "$m" > /dev/null || return 0
    "$r/bin/mount" -o remount,ro "$m"
    case $(mnt_opts "$m") in *,ro,*) return 10 ;; esac
    card_held "$m"
    return 11
}

card_held() {
    local h= p s n
    while read -r p s n; do
        [ -z "$p" ] || h="$h${h:+ }$p:$n"
    done << EOF
$(card_holders "$1" "$pr")
EOF
    put "$t/funeos.cardheld" "${h:-none}"
}

close_out() {
    tell "$1"
    clist="$clist${clist:+; }$1${2:+ (was $2)}"
    case $1 in *" closed: unmounted") ;; *) ckeep=1 ;; esac
}

card_rec() {
    local h=$hung l=$bleft e= b=
    card_android
    case $1 in
        glrestart) e="sysrq b" ;;
        hang)
            e="reboot -n -f"
            [ ! -e "$t/funeos.poweroff" ] && [ $fam != mt8590 ] || e="poweroff -n -f"
            ;;
        taint) e="reboot -n -f" ;;
        reset) e="the reset write" ;;
        recovery)
            e=init
            { [ $2 != 1 ] && [ $fam != mt8590 ]; } || e="reboot -n -f"
            ;;
        rescue) e=init ;;
        poweroff)
            e=rcK
            if [ $fam = x1600 ] || [ $fam = ap80 ]; then
                e=init
                [ $2 != 1 ] || e="poweroff -n -f"
            elif [ $fam = mt8590 ] || [ -n "${gloff:-}" ]; then
                e="poweroff -n -f"
            fi
            ;;
        deadend:*) e="the screen" ;;
    esac
    if [ -n "$ckeep" ]; then
        crecn=$((crecn + 1))
        bounded_for 5 cardrec_put "$d" "$$.$crecn" "$(cardrec_line "$1" "$e" "$clist")" ||
            say "card close record not written to $d/sd.close"
    elif [ $h = 0 ] && [ -z "$cleft" ]; then
        read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
        bounded_for 5 cardrec_drop "$d" "${b:-none}"
        case $? in
            0) ;;
            2) say "card close record removed, /data not synced" ;;
            *) say "card close record not dropped from $d/sd.close" ;;
        esac
    fi
    hung=$h
    bleft=$l
}

card_told_save() {
    local f=$d/sd.close l= a x b=
    rm -f "$d"/sd.close.*.tmp
    [ -f "$f" ] || return 0
    read -r l 2> /dev/null < "$f"
    a=${l%% *}
    [ "$a" != told ] || return 0
    x=${l#"$a"}
    x=${x# }
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    if [ -n "$b" ] && [ "$a" = "$b" ]; then
        cardrec_drop "$d" "$b"
        case $? in
            0) say "card close record of this boot dropped at the start" ;;
            2) say "card close record removed, /data not synced" ;;
            *) say "card close record not dropped from $f" ;;
        esac
        return 0
    fi
    case $a in
        none) tell "card close record of boot $a: $x" ;;
        ????????-????-????-????-????????????)
            case $a in
                *[!0-9a-f-]*) tell "card close record of an unknown boot: $l" ;;
                *) tell "card close record of boot $a: $x" ;;
            esac
            ;;
        *) tell "card close record of an unknown boot: $l" ;;
    esac
    cardrec_put "$d" "$1" "told $l" || say "card close record not marked told"
}

card_told() {
    local h=$hung l=$bleft
    crecn=$((crecn + 1))
    bounded_for 5 card_told_save "$$.$crecn"
    hung=$h
    bleft=$l
}

card_known() {
    local a b n m x node= dev= was= cid=
    csrc= cvol= cnum=
    read -r was cvol 2> /dev/null < "$t/funeos.cardrw"
    read -r cid 2> /dev/null < "$t/funeos.cardcid"
    rm -f "$t/funeos.cardrw"
    case $(mnt_opts "$asd") in *,rw,*) ;; *) return 1 ;; esac
    while read -r a b n x m x; do
        [ "$m" != "$asd" ] || dev=$n
    done < "$r/proc/self/mountinfo"
    while read -r a m x; do
        [ "$m" != "$asd" ] || node=$a
    done < "$r/proc/mounts"
    n= x=
    read -r n 2> /dev/null < "$r/sys/class/block/${node##*/}/dev"
    m=${node##*/}
    read -r x 2> /dev/null < "$r/sys/block/${m%p[0-9]*}/device/cid"
    if [ -z "$cid" ] || [ -z "$cvol" ] || [ "$dev" != "$was" ] || [ "$n" != "$was" ] || [ "$x" != "$cid" ]; then
        say "card check record left open, this mount has no record of its own"
        return 1
    fi
    csrc=$r$node cnum=$was
}

card_stamp() {
    local rc=0 n=
    [ -n "$1" ] || return 0
    read -r n 2> /dev/null < "$r/sys/class/block/${1##*/}/dev"
    if [ "$n" != "$cnum" ]; then
        say "card check record left open, the card was taken out before the unmount"
        return 0
    fi
    bounded_for 5 "$r/usr/bin/funeos-fatck" --close "$1" --record "$d/fatcheck.vol" --vol "$cvol" || rc=$?
    say "card check record after the unmount: funeos-fatck --close exit $rc"
}

card_android() {
    [ $fam = a105 ] && grep -q ' closed ' "$d/fatcheck.vol" 2> /dev/null || return 0
    bounded_for 5 "$r/usr/bin/funeos-abrefill" next && return 0
    if vol_reopen 's/ closed [^ ]*$//'; then
        say "android starts next, card check records left open"
    else
        say "android starts next, fatcheck.vol lines not reopened"
    fi
}

card_said() {
    local h=
    case $2 in
        0) close_out "card $1 closed: unmounted" $4 ;;
        10) close_out "card $1 closed: read only" $4 ;;
        11)
            read -r h 2> /dev/null < "$t/funeos.cardheld"
            close_out "card $1 closed: still rw, held by ${h:-none}" $4
            ;;
        *) close_out "card $1 not closed, exit $2" $4 ;;
    esac
    case $2 in 0 | 10) ;; *) return 0 ;; esac
    if [ "$1" = "$asd" ] && [ $2 = 10 ]; then
        case $3 in *,rw,*) true > "$t/funeos.cardro" ;; *) [ "$gate_v" != "$asd" ] || true > "$t/funeos.cardro" ;; esac
    fi
    if [ "$1" = "$gate_v" ] && { [ $2 = 0 ] || [ -z "$gate_own" ]; }; then
        gate_v=
        gate_own=
    fi
    return 0
}

card_close() {
    local w=$1 k=$2 s=$(($1 + 20)) v o= rc x=ro y src=
    clist=$cpend ckeep=${cpend:+1} cpend=
    set --
    o=$(mnt_opts "$asd") && set -- "$asd"
    case $o in *,rw,*) x=rw ;; *) rm -f "$t/funeos.cardrw" ;; esac
    [ -z "$gate_own" ] || ! mnt_opts "$gate_v" > /dev/null || set -- "$@" "$gate_v"
    [ $# -gt 0 ] || { card_rec "$k" 0; return 0; }
    if [ $hung != 0 ]; then
        close_out "card close skipped, a bounded call left running"
        card_rec "$k" 2
        return 2
    fi
    if card_stuck; then
        close_out "card stuck: no completions over the D window, not closed"
        card_rec "$k" 2
        return 2
    fi
    mtp_strays
    svc_strays
    rm -f "$t/funeos.cardheld"
    if [ $fam = x1600 ]; then
        if [ -e "$t/funeos.cardrw" ]; then
            bounded_for 10 "$r/usr/bin/funeos-syncfs" "$asd" || rm -f "$t/funeos.cardrw"
            if [ -n "$bleft" ]; then
                close_out "card $asd closed: left running after 10 s" $x
                cleft=1
                card_rec "$k" 1
                return 1
            fi
            ! card_known || src=$csrc
        fi
        rc=0
        bounded_for $s sh "$r/usr/libexec/funeos-cardfw" -w "$w" close || rc=$?
        if [ -n "$bleft" ]; then
            close_out "card $asd closed: left running after $s s" $x
            cleft=1
            card_rec "$k" 1
            return 1
        fi
        case $rc in
            12 | 13)
                bounded_for 10 "$r/usr/bin/funeos-syncfs" "$asd"
                if [ -n "$bleft" ]; then
                    close_out "card $asd closed: left running after 10 s" $x
                    cleft=1
                    card_rec "$k" 1
                    return 1
                fi
                close_out "card $asd closed: synced, writer lock held, not unmounted" $x
                ;;
            *)
                card_said "$asd" $rc "$o" $x
                [ $rc != 0 ] || card_stamp "$src"
                ;;
        esac
        card_rec "$k" 0
        return 0
    fi
    for v in "$@"; do
        y=ro
        [ "$v" != "$asd" ] || y=$x
        bounded_for 10 "$r/usr/bin/funeos-syncfs" "$v" || [ "$v" != "$asd" ] || rm -f "$t/funeos.cardrw"
        if [ -n "$bleft" ]; then
            close_out "card $v closed: left running after 10 s" $y
            cleft=1
            card_rec "$k" 1
            return 1
        fi
        [ "$v" != "$asd" ] || [ ! -e "$t/funeos.cardrw" ] || ! card_known || src=$csrc
        rc=0
        bounded_for 10 card_shut "$v" || rc=$?
        if [ -n "$bleft" ]; then
            close_out "card $v closed: left running after 10 s" $y
            cleft=1
            card_rec "$k" 1
            return 1
        fi
        card_said "$v" $rc "$o" $y
        [ $rc != 0 ] || [ "$v" != "$asd" ] || card_stamp "$src"
    done
    card_rec "$k" 0
    return 0
}

rrec() {
    rm -f "$t/funeos-rescue.card"
    if put "$t/funeos-rescue.card" "$*"; then
        say "rescue card: $*"
    else
        say "rescue card record not written: $*"
    fi
}

card_marked() {
    local x= y=
    read -r x y 2> /dev/null < "$t/funeos-rescue.card"
    case "$x $y" in "rw unchecked" | "ro "?*) return 0 ;; esac
    return 1
}

mtp_stop() {
    umtprd_on || return 0
    if [ $fam = mt8590 ]; then
        mtp_strays
        gadget
        return 0
    fi
    gadget_v1
    ! umtprd_on || mtp_cut
}

card_try() {
    local rc=0
    bounded_for "$@" || rc=$?
    [ -z "$bleft" ] || return 125
    return $rc
}

card_wait() {
    echo $blv 2> /dev/null > "$bl"
    bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "checking the card, keep it in"
    cnt=1
}

check_stop() {
    local p= x i=0
    read -r p x 2> /dev/null < "$t/funeos.fatck"
    [ -n "$p" ] && named "$p" funeos-fatck || return 0
    say "card check $p of funeos still running, stopped"
    kill "$p" 2> /dev/null
    while named "$p" funeos-fatck && [ $i -lt 50 ]; do
        sleep 0.2
        i=$((i + 1))
    done
}

card_loose() {
    local x= y=
    read -r x y 2> /dev/null < "$t/funeos-rescue.card"
    [ "$x $y" = "rw unchecked" ]
}

rcard() {
    local dev i=0 x f p rc ro= h loose= cid= lty lnode lrec
    local cans ccls crep cwhy ckey cscale
    lun_clear
    if lun_set; then
        rrec exported
        return 0
    fi
    mtp_stop
    while fixing && [ $i -lt 650 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    i=0
    while cardfw_live && [ $i -lt 300 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    if fixing; then
        rrec busy card repair running
        return 0
    fi
    if cardfw_live; then
        rrec busy card firmware restore running
        return 0
    fi
    if [ -e "$t/funeos.mkfs" ]; then
        rrec none card being formatted
        return 0
    fi
    if [ -e "$t/funeos.fatfix.want" ]; then
        if sh "$r/usr/libexec/funeos-datafw" battery < /dev/null >> "$log" 2>&1; then
            h=$hung
            fix_card
            hung=$h
            if fixing; then
                rrec none card repair still running
                return 0
            fi
        else
            say "card repair asked, battery low, not run"
        fi
    fi
    if sd_on; then
        if sd_rw; then
            if card_loose; then
                rrec rw unchecked
            else
                rrec rw
            fi
            return 0
        fi
        if ! runmount; then
            rrec busy card still mounted
            return 0
        fi
    fi
    check_stop
    for f in "$t/funeos.fatck" "$t/funeos.fatfix"; do
        [ -e "$f" ] || continue
        p=
        read -r p x 2> /dev/null < "$f"
        if named "$p" funeos-fatck; then
            rrec none card not responding
            return 0
        fi
        rm -f "$f"
        say "stale ${f##*/} of ${p:-no pid} removed"
    done
    if [ ! -e "$r/dev/mmcblk0" ]; then
        rrec none no card
        return 0
    fi
    if [ $hung != 0 ]; then
        rrec none card not responding
        return 0
    fi
    rc=0
    card_layout mmcblk0 3 || rc=$?
    if [ $hung != 0 ]; then
        rrec none card not responding
        return 0
    elif [ $rc != 0 ]; then
        rrec none card not read
        return 0
    elif [ "$lnode" = - ] || [ ! -e "$r/dev/$lnode" ]; then
        rrec none no card
        return 0
    fi
    dev=$r/dev/$lnode
    sd_strays
    rc=0
    fmtpend mmcblk0 "$lnode" || rc=$?
    if [ $hung != 0 ]; then
        rrec none card not responding
        return 0
    elif [ $rc = 9 ]; then
        rrec none format not finished
        return 0
    elif [ $rc != 0 ]; then
        rrec none card does not mount
        return 0
    fi
    x=
    read -r x 2> /dev/null < "$r/sys/block/mmcblk0/ro"
    read -r cid 2> /dev/null < "$r/sys/block/mmcblk0/device/cid"
    if [ -n "$lty" ] && [ "$x" != 1 ]; then
        card_sound "$dev" "$d" card_try card_wait "$t/funeos-rescue.checked"
        case $cans in
            running)
                rrec none card check still running
                return 0
                ;;
            changed)
                rrec none card not read
                return 0
                ;;
            errors)
                ro="card has errors, fix on a computer"
                [ "$crep" != 1 ] || ro="card has errors, START FUNE to fix"
                ;;
            pending) ro="repair pending" ;;
            unchecked)
                if [ $fam = x1600 ]; then
                    loose=unchecked
                else
                    ro="check needed"
                fi
                ;;
        esac
    elif [ "$x" = 1 ]; then
        ro="write protected"
    fi
    rc=0
    card_mount "$dev" "$lty" ${ro:+ro} || rc=$?
    if [ $rc = 2 ]; then
        rrec none card mount point not empty
    elif [ $rc != 0 ]; then
        rrec none card does not mount
    elif [ -n "$ro" ]; then
        rrec ro "$ro"
    else
        [ -n "$loose" ] || card_mark "$dev" "$sd" "$cid" card_try
        rrec rw $loose
    fi
}

mt_rec() {
    if [ "$m" = menu ]; then
        rrec "$@"
    else
        say "dead end card: $*"
    fi
}

mt_card() {
    local m=$1 sd=$asd disk dev f p i=0 x rc ro= seen= lty lnode lrec
    local cans ccls crep cwhy ckey cscale
    cmnt= cdead=
    if [ "$m" = menu ]; then
        lun_clear
        if lun_set; then
            rrec exported
            return 1
        fi
        while fixing && [ $i -lt 650 ]; do
            sleep 0.2
            i=$((i + 1))
        done
    elif lun_set; then
        mt_rec busy the card is in use by USB
        return 1
    fi
    if fixing; then
        mt_rec busy card repair running
        return 1
    fi
    if [ -e "$t/funeos.mkfs" ]; then
        mt_rec none card being formatted
        return 1
    fi
    if sd_on; then
        if sd_rw; then
            cmnt=$sd
            mt_rec rw
            return 0
        fi
        if ! runmount; then
            mt_rec busy card still mounted
            return 1
        fi
    fi
    check_stop
    for f in "$t/funeos.fatck" "$t/funeos.fatfix"; do
        [ -e "$f" ] || continue
        p=
        read -r p x 2> /dev/null < "$f"
        if named "$p" funeos-fatck; then
            mt_rec none card not responding
            return 1
        fi
        rm -f "$f"
        say "stale ${f##*/} of ${p:-no pid} removed"
    done
    if ! disk=$(card_disk) || [ ! -e "$r$blk/$disk" ]; then
        cdead=none
        mt_rec none no card
        return 1
    fi
    if [ $hung != 0 ]; then
        mt_rec none card not responding
        return 1
    fi
    rc=0
    card_layout "$disk" 3 || rc=$?
    if [ $hung != 0 ]; then
        mt_rec none card not responding
        return 1
    elif [ $rc != 0 ]; then
        mt_rec none card not read
        return 1
    elif [ "$lnode" = - ] || [ ! -e "$r$blk/$lnode" ]; then
        cdead=none
        mt_rec none no card
        return 1
    fi
    dev=$r$blk/$lnode
    [ "$m" != menu ] || sd_strays
    rc=0
    fmtpend "$disk" "$lnode" || rc=$?
    if [ $hung != 0 ]; then
        mt_rec none card not responding
        return 1
    elif [ $rc = 9 ]; then
        mt_rec none format not finished
        return 1
    elif [ $rc != 0 ]; then
        mt_rec none card does not mount
        return 1
    fi
    x=
    read -r x 2> /dev/null < "$r/sys/block/$disk/ro"
    if [ -n "$lty" ] && [ "$x" != 1 ]; then
        [ "$m" != menu ] || seen=$t/funeos-rescue.checked
        card_sound "$dev" "$d" card_try card_wait "$seen"
        cdead=$cans
        case $cans in
            running)
                mt_rec none card check still running
                return 1
                ;;
            changed)
                mt_rec none card not read
                return 1
                ;;
            errors) ro="card has errors, fix on a computer" ;;
            pending) ro="repair pending" ;;
            unchecked) ro="check needed" ;;
        esac
    elif [ "$x" = 1 ]; then
        ro="write protected"
        cdead=protected
    fi
    if [ "$m" != menu ]; then
        [ "$lty" != exfat ] || [ -e "$r/etc/funeos/exfat.rw" ] || ro=${ro:-"card is exfat, read only"}
        if [ -n "$ro" ]; then
            mt_rec ro "$ro"
            return 1
        fi
        sd=$t/mnt-logs
    fi
    rc=0
    card_mount "$dev" "$lty" ${ro:+ro} || rc=$?
    if [ $rc = 2 ]; then
        mt_rec none card mount point not empty
    elif [ $rc != 0 ]; then
        mt_rec none card does not mount
    elif [ -n "$ro" ]; then
        mt_rec ro "$ro"
    else
        cmnt=$sd
        mt_rec rw
        return 0
    fi
    return 1
}

rexport() {
    runmount
    if sd_on || fixing || cardfw_live || [ ! -e "$r/dev/mmcblk0" ]; then
        say "rescue usb storage refused, the card is busy"
        return 1
    fi
    if lun_set && bound; then
        rrec exported
        return 0
    fi
    if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
        say "rescue usb storage not set, restart asked"
        return 1
    fi
    mtp_stop
    if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
        say "rescue usb storage not set, restart asked during the mtp stop"
        return 1
    fi
    if grep -q ' closed ' "$d/fatcheck.vol" 2> /dev/null && ! vol_reopen 's/ closed [^ ]*$//'; then
        say "rescue usb storage not set, fatcheck.vol lines not reopened"
        rbusy="changes not saved"
        return 1
    fi
    writer_bump
    if adb_want; then
        base_gadget adb "$r/dev/mmcblk0"
    else
        base_gadget - "$r/dev/mmcblk0"
    fi
    if lun_set && bound; then
        rrec exported
        return 0
    fi
    if lun_set; then
        say "rescue usb storage not bound, the lun set"
        lun_clear
        rbusy="usb storage not bound"
    else
        say "rescue usb storage not set"
    fi
    return 1
}

vgroup() {
    local p g x a b s q y
    read -r p g x 2> /dev/null < "$t/funeos-rescue.verb" || return 1
    case $g in '' | 0 | *[!0-9]*) return 1 ;; esac
    for p in "$pr"/[0-9]*/stat; do
        read -r a b s q y x 2> /dev/null < "$p" || continue
        [ "$y" = "$g" ] && [ "$s" != Z ] && return 0
    done
    return 1
}

vwait() {
    local i=0
    vgroup || return 0
    say "rescue verb group running, waiting up to 60 s"
    while vgroup && [ $i -lt 300 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    vgroup && say "rescue verb group still running after 60 s, cut"
    return 0
}

gone_wait() {
    local i=0
    while [ $i -lt 600 ]; do
        set -- "$d".gone.*
        [ -e "$1" ] || [ -L "$1" ] || return 0
        sleep 0.2
        i=$((i + 1))
    done
    say "funeos.gone dirs still there after 120 s"
}

card_leave() {
    local sd=$sd x=
    case $fam in
        x1600) ;;
        ap80 | mt8590) sd=$asd ;;
        *) return 0 ;;
    esac
    [ $fam = mt8590 ] || card_marked || return 0
    cown=1
    if runmount; then
        rm -f "$t/funeos-rescue.card"
        return 0
    fi
    read -r x 2> /dev/null < "$t/funeos-rescue.card"
    say "card left to funeos as it is, ${x:-no record}"
}

rleave() {
    say "$1"
    vwait
    lun_clear
    rbusy=
    if lun_set; then
        rtook=2
        rums=1
        rrec exported
        say "rescue stays, usb storage held"
        return 0
    fi
    rtook=1
    card_leave
    resc= rwhy= gwhy= rums=0 rlogo=0 pst=
    say "rescue left"
    data_stop && settle && data_dir
}

rdead() {
    if [ $fam = mt8590 ]; then
        dlm=1 cnm=
        if boot_mark "$cnb"; then
            cnm=1
        else
            say "$1, crash net boot mark not written to $cnb, a power cycle keeps n"
        fi
    fi
    crash_dead "$@"
}

slot_reset() {
    if [ -n "$pst" ] && [ "$(slot_id)" != "$pst" ]; then
        put_n 0 || say "player slot changed, n not reset"
        put "$crashes" 0
        put "$memx" 0
    fi
}

rexit() {
    local e=$1 rc=0 back=0
    [ -z "$cmark" ] || rrec "$cmark"
    cmark=
    if [ -e "$lock/stop" ]; then
        vwait
        lun_clear
        quit "rescue exit $status, stopped"
    fi
    if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
        rleave "rescue exit $status, restart"
        return 0
    fi
    if [ $killed = 0 ]; then
        case $status in
            0 | 10)
                lun_clear
                [ -z "$rq" ] || vwait
                card_leave
                [ "$e" != data ] || data_stop || return 0
                jrun || rc=$?
                if [ $rc = 1 ]; then
                    say "rescue exit $status, data dir not settled"
                    resc=journal rwhy= gwhy= rums=0
                    return 0
                fi
                [ $rc = 0 ] || say "data dir: two copies kept, funeos starts on funeos"
                case $e in
                    crash)
                        put_n 0 || say "rescue exit $status, n not reset"
                        put "$crashes" 0
                        ;;
                    memory)
                        put "$memx" 0 || say "rescue exit $status, m not reset"
                        ;;
                    package)
                        put_n 0 || say "rescue exit $status, n not reset"
                        put "$crashes" 0
                        put "$memx" 0
                        rm -f "$gls" "$glb"
                        ;;
                    *) [ $fam != ap80 ] || put_n 0 || say "rescue exit $status, n not reset" ;;
                esac
                slot_reset
                safe1=0
                [ $status = 0 ] || safe1=1
                resc= rwhy= gwhy= rums=0 rlogo=0 pst=
                data_dir
                say "rescue exit $status, start funeos"
                return 0
                ;;
            11)
                say "rescue exit 11, reboot"
                vwait
                lun_clear
                slot_reset
                rescue_close
                rfix_term
                fix_card off
                rm -rf "$lock"
                "$r/sbin/reboot"
                exit 0
                ;;
            12)
                say "rescue exit 12, poweroff"
                vwait
                lun_clear
                rescue_close
                put_n 0
                rfix_term
                fix_card off
                rm -rf "$lock"
                wdt_stop
                [ $fam != mt8590 ] || { mt_down; exit 0; }
                "$r/sbin/poweroff"
                exit 0
                ;;
            13)
                say "rescue exit 13, recovery"
                vwait
                lun_clear
                if lun_set; then
                    rums=1
                    rrec exported
                    return 0
                fi
                upt_back || back=1
                case $fam in x1600 | ap80) upt_note ;; esac
                runmount
                gone_wait
                put_n 0
                case $e in memory | package) put "$memx" 0 ;; esac
                if [ $fam = ap80 ] && { [ $back = 1 ] || ! recovery_gate; }; then
                    usame=
                    resc=recovery rwhy=
                    return 0
                fi
                recovery || rc=$?
                [ "$rc" != 2 ] || rleave "rescue exit 13, recovery held"
                return 0
                ;;
            14)
                say "rescue exit 14, card step"
                rm -f "$t/funeos-rescue.checked"
                lun_clear
                rums=0 gwhy=
                if lun_set; then
                    rums=1
                    rrec exported
                fi
                return 0
                ;;
            15)
                if rexport; then
                    rums=1
                else
                    rums=0
                    rbusy=${rbusy:-card busy}
                fi
                return 0
                ;;
            16)
                if [ $fam = mt8590 ]; then
                    say "rescue exit 16, download mode keys held"
                    vwait
                    lun_clear
                    runmount
                    rm -rf "$lock"
                    mt_down
                    exit 0
                fi
                ;;
        esac
    fi
    crash_take "$status" "$n" "$c"
    log_keep
    lun_clear
    rums=0
    if [ -n "$rq" ]; then
        vwait
        quiet_mark rescue "$rq"
        rq= resc= rwhy= gwhy= rlogo=0
        if data_stop && settle; then
            card_leave
            slot_reset
            safe1=0 pst=
            data_dir
            say "rescue exit $status, quiet rescue crash, start funeos"
        else
            say "rescue exit $status, quiet rescue crash, rescue $resc"
        fi
        return 0
    fi
    rcrash=$((rcrash + 1))
    if [ $rcrash -lt 3 ]; then
        say "rescue exit $status, rescue crash $rcrash, restart"
        return 0
    fi
    say "rescue exit $status, rescue crash $rcrash, dead end: the recovery menu crashed 3 times"
    vwait
    rdead "rescue crashed" "recovery menu crashed 3 times" "stopped"
}

data_dir() {
    mkdir -p "$d"
    [ -L "$d" ] || chmod go-rw "$d" 2> /dev/null
}

rpass() {
    local e=$resc sd=$sd
    [ "$e" != package ] || [ -z "$pst" ] || [ "$(slot_id)" = "$pst" ] || rwhy=
    { [ $fam != ap80 ] && [ $fam != mt8590 ]; } || sd=$asd
    rmode=1
    gadget
    if [ $rums = 0 ]; then
        if [ $fam = mt8590 ]; then
            mt_card menu
        else
            rcard
        fi
        lun_set && rums=1
        if [ -n "$rbusy" ]; then
            ! card_marked || read -r cmark 2> /dev/null < "$t/funeos-rescue.card"
            rrec busy "$rbusy"
            rbusy=
        fi
    fi
    rm -f "$t/funeos.hb" "$t/funeos.home" "$t/funeos.healthy" "$t/funeos.stop" "$t/funeos.rescue" "$t/funeos.web"
    webkeep=0
    bin=$rbin
    rq=
    set -- --rescue "$e"
    if [ "$e" = firmware ] && [ -n "$hkg" ]; then
        set -- "$@" --known-good "$hkg"
    elif [ "$e" = firmware ] || [ "$e" = keepk ]; then
        [ -z "$hcls" ] || set -- "$@" --class "$hcls"
        set -- "$@" --version "$hver" --seq "$hseq" --size "$hsize" --mtime "$hmt" --build "$hbld" --image "$himg"
    elif [ "$e" = player ]; then
        set -- "$@" --version "$hver" --seq "$hseq" --size "$hsize" --mtime "$hmt" --need "$hneed" --image "$himg"
        [ -z "$hq" ] || set -- "$@" --quiet
        [ -z "$hq" ] || rq="quiet $hver $hseq"
        [ -z "$hb" ] || set -- "$@" --back
    fi
    if [ "$e" = firmware ] || [ "$e" = keepk ] || [ "$e" = player ]; then
        resc=menu
        hent= hcls= hver= hseq= hsize= hmt= hbld= himg= hkg= hneed= hq= hb=
    fi
    [ -z "${gwhy:-$rwhy}" ] || set -- "$@" --why "${gwhy:-$rwhy}"
    [ -n "$pst" ] || ! data_up || pst=$(slot_id)
    if slot player && data_up; then
        set -- "$@" --player "${pver:--}"
    fi
    [ $rums = 0 ] || set -- "$@" --ums
    [ $rlogo = 0 ] || set -- "$@" --logo
    (
        echo 0 2> /dev/null > "$r/proc/self/oom_score_adj" || exit 125
        FUNEOS_RUN_DIR=$t
        export FUNEOS_RUN_DIR
        exec "$bin" "$@"
    ) 3>&- < /dev/null >> "$log" 2>&1 &
    child=$!
    hbs=0
    asked=0
    checked=0
    put "$lock/child" "$child"
    say "rescue $child $*"
    watch
    rm -f "$lock/child"
    child=
    rexit "$e"
    rmode=0
    rran=1
}

cmd_rcard() {
    [ $fam = x1600 ] || { echo "funeos.sh: rcard runs on the v1 and r1" >&2; exit 2; }
    run_dir || { echo "funeos.sh: run dir $t not usable" >&2; exit 1; }
    lock_take || { echo "funeos.sh: a launcher runs, rcard refused" >&2; exit 1; }
    rcard
    rm -rf "$lock"
    cat "$t/funeos-rescue.card" 2> /dev/null
    exit 0
}

safe_next() {
    local f=$d/safe.next
    [ -e "$f" ] || [ -L "$f" ] || return 0
    rm -f "$f"
    sync
    if [ -e "$f" ] || [ -L "$f" ]; then
        say "safe.next not removed, a normal start"
        return 0
    fi
    safe1=1
    say "safe.next taken, one start in safe mode"
}

rec_missed() {
    true > "$t/funeos.norec" || say "funeos.norec not written"
}

want_drop() {
    local f=$d/recovery.want h=$r/dev/funeos.norec
    if [ $fam = dx160 ] && [ -f "$h" ]; then
        rm -f "$h"
        say "play held at power on, recovery not opened"
        rec_missed
    fi
    [ -e "$f" ] || [ -L "$f" ] || return 0
    [ -e "$t/funeos.update" ] || rec_missed
    rm -f "$f"
    sync
    if [ -e "$f" ] || [ -L "$f" ]; then
        say "recovery.want of an earlier start not removed"
    else
        say "recovery.want of an earlier start removed"
    fi
}

launch() {
    local n c mx mode bin arg p u first=0 why scr b1=0 hand ul ia
    cd /
    umask 022
    echo 1 2> /dev/null > "$r/proc/sys/fs/protected_symlinks"
    echo 1 2> /dev/null > "$r/proc/sys/fs/protected_hardlinks"
    for p in shmmax shmall msgmni msgmnb; do
        echo 0 2> /dev/null > "$r/proc/sys/kernel/$p"
    done
    echo "0 0 0 0" 2> /dev/null > "$r/proc/sys/kernel/sem"
    if [ $fam != ap80 ] || [ $cfs = 1 ]; then
        for p in kptr_restrict dmesg_restrict; do
            echo 1 2> /dev/null > "$r/proc/sys/kernel/$p"
        done
        for p in all default; do
            echo 0 2> /dev/null > "$r/proc/sys/net/ipv4/conf/$p/accept_redirects"
        done
        if [ -e "$r/proc/sys/net/ipv4/tcp_min_snd_mss" ]; then
            echo 512 2> /dev/null > "$r/proc/sys/net/ipv4/tcp_min_snd_mss"
        else
            echo 0 2> /dev/null > "$r/proc/sys/net/ipv4/tcp_sack"
        fi
        echo 1 2> /dev/null > "$r/proc/sys/kernel/print-fatal-signals"
        [ -z "$r" ] && mount -o remount,hidepid=2 /proc 2> /dev/null
    fi
    trap '' USR1
    [ -e "$t/funeos.booted" ] || b1=1
    data_mark
    if [ -x "$r/usr/bin/adbon" ]; then
        read -r u 2>/dev/null < "$k/UDC"
        if [ -z "$u" ] && { [ $fam = x1600 ] || [ $fam = none ]; }; then
            "$r/sbin/ifconfig" lo 127.0.0.1 up < /dev/null > /dev/null 2>&1
            rec lo end $?
        fi
        if adb_want; then
            [ $fam = ap80 ] || rec adb on
            if [ -z "$u" ]; then
                rec adbon start
                "$r/usr/bin/adbon" < /dev/null > /dev/null 2>&1
                rec adbon end $?
            fi
        else
            rec adb off
            if [ $b1 = 1 ] && [ -x "$as" ]; then
                "$as" gadget < /dev/null > /dev/null 2>&1 3<&-
                "$as" off < /dev/null > /dev/null 2>&1 3<&-
                base_gadget
            fi
        fi
    fi
    if ! run_dir && { [ -n "$rdkeep" ] || { mtp_strays; ! run_dir; }; }; then
        tell "run dir $t not usable, not started, deadend rundir"
        scr="turn it off and on again"
        [ $fam != mt8590 ] || scr="hold power for 12 s to restart"
        echo $blv 2> /dev/null > "$bl"
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" \
            "temporary files not ready" "$scr"
        exit 1
    fi
    if true >> "$log"; then chmod 600 "$log" 2> /dev/null; else nolog; fi
    if [ $fam = none ]; then
        why="board file says '$board'" scr="unknown player model"
        [ -e "$r/etc/funeos/board" ] || why="no board file" scr="player model not set"
        tell "$why, not started"
        [ $b1 = 1 ] && [ -x "$rbin" ] && [ -f "$r/etc/init.d/S12z_funeos_rescue" ] && rdone
        dead_mark deadend board
        echo $blv 2> /dev/null > "$bl"
        bounded_for 5 "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "start failed" "$scr"
        exit 1
    fi
    lock_take || exit 0
    charge_on "launcher start"
    rm -f "$t/funeos.charged"
    rm -f "$t/funeos.deadend"
    if [ -e "$t/funeos.cardro" ]; then
        bounded "$r/bin/mount" -o remount,rw "$asd" || say "card $asd not remounted rw after its close"
        rm -f "$t/funeos.cardro"
    fi
    dlm_stop
    if [ $fam = mt8590 ] && [ -z "$r" ]; then
        if mtp_left; then
            say "gadget left as it is while mtp uid process $mtp_pid runs, the player switches it"
        else
            gadget_mt
        fi
        data_mt
    fi
    data_here
    card_told
    { [ -e "$t/funeos.touchoff" ] || [ $orphan = 1 ]; } && touch_pair
    wd_open
    rkey $b1
    data_setup
    if [ $fam = x1600 ]; then
        for p in wpa_supplicant.conf wifi_network.txt user.ini; do
            [ -f "$r/usr/data/$p" ] && [ ! -L "$r/usr/data/$p" ] && chmod 600 "$r/usr/data/$p"
        done
    fi
    echo -1000 2> /dev/null > "$r/proc/self/oom_score_adj"
    trap on_term TERM
    trap on_req USR1
    rm -f "$tick"
    mkfifo "$tick"
    [ -p "$tick" ] && command exec 3<> "$tick" && fifo=1
    [ $fifo = 1 ] || tell "tick fifo $tick not usable, 2 s polls"
    [ -e "$t/funeos.booted" ] || { first=1; true > "$t/funeos.booted"; }
    if [ $fam = a105 ]; then
        rc=0
        FUNEOS_RUN_DIR=$t
        export FUNEOS_RUN_DIR
        bounded "$r/usr/bin/funeos-abrefill" early || rc=$?
        if [ $rc = 10 ]; then
            say "update pending, reboot to recovery"
            card_android
            rm -rf "$lock"
            "$r/sbin/reboot"
            exit 0
        fi
        [ $rc = 11 ] && chargewait
    fi
    crash_take left
    [ $first = 0 ] || { logs_age; log_turn; log_lost; }
    taint_notice
    [ $first = 0 ] || ktext start
    [ $first = 0 ] || pmu_boot
    p=
    read -r p 2> /dev/null < "$d/fatcheck.build"
    if [ -n "$build" ] && [ "$p" != "$build" ]; then
        if [ ! -e "$d/fatcheck.vol" ]; then
            put "$d/fatcheck.build" "$build"
        elif vol_reopen '/^[^ ]* [^ ]* partial /s/ closed [^ ]*$//'; then
            put "$d/fatcheck.build" "$build"
        else
            say "fatcheck.vol partial lines not reopened, retried at the next start"
        fi
    fi
    if { [ $fam = x1600 ] || [ $fam = ap80 ] || [ $fam = dx160 ] || [ $fam = m500 ] || [ $fam = r4 ] ||
        { { [ $fam = a105 ] || [ $fam = mt8590 ]; } && slept_last; }; } && [ $first = 1 ] &&
        [ "$(num "$runs")" != 0 ] && ! crash_sign; then
        say "n $(num "$runs") from the last boot, no crash sign, n 0"
        put_n 0
    fi
    if [ $fam = m500 ] && [ $first = 1 ]; then
        if [ -r "$t/m500audio" ]; then
            while IFS= read -r ia; do
                say "init audio: $ia"
            done < "$t/m500audio"
        else
            say "init audio: no $t/m500audio, the init started no audio userland"
        fi
    fi
    if { [ $fam = mt8590 ] || [ $fam = r4 ]; } && [ $first = 1 ] && [ -e "$cnb" ]; then
        n=$(num "$runs")
        if [ "$n" -ge 3 ] && cycled "$cnb"; then
            if put_n 0; then
                say "n $n from the crash net dead end of an earlier boot, n 0"
                rm -f "$cnb"
            else
                say "n $n from the crash net dead end of an earlier boot, n 0 not written"
            fi
        elif [ "$n" -lt 3 ]; then
            rm -f "$cnb"
        fi
    fi
    if [ $fam = ap80 ]; then
        if adb_want; then
            rec adb on
        else
            rec adb off
        fi
        gadget
    fi
    gpu_rest
    case $fam in a105 | m500 | dx160) safe_next ;; esac
    case $fam in m500 | dx160) want_drop ;; esac
    [ $fam != m500 ] || true 2> /dev/null > "$t/funeos.menu" || say "funeos.menu not written"
    [ -n "$resc" ] || ! card_marked || card_leave
    while :; do
        data_here
        if [ -e "$lock/stop" ]; then
            [ $rums = 0 ] || lun_clear
            quit stopped
        fi
        if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
            if [ $rran = 1 ] && [ -n "$resc" ] && [ $rtook = 0 ]; then
                rleave "restart between rescue passes"
                continue
            fi
            rm -f "$lock/restart" "$t/funeos.restart" "$t/funeos.web"
            if [ $rtook != 2 ]; then
                put_n 0
                put "$crashes" 0
                put "$memx" 0
            fi
            rtook=0
        fi
        rran=0
        taint_check
        n=${nmem:-$(num "$runs")}
        c=$(num "$crashes")
        mx=$(num "$memx")
        if [ -n "$resc" ]; then
            rpass
            continue
        fi
        if [ $n -ge 3 ] && { [ $fam = x1600 ] || [ $fam = dx160 ] || [ $fam = m500 ] || [ $fam = r4 ]; }; then
            crashnet $n || { [ $fam != m500 ] && [ $fam != dx160 ]; } || continue
            n=${nmem:-$(num "$runs")}
        elif [ $fam = a105 ] && { [ $n -ge 3 ] || { [ $c -ge 3 ] && [ ! -e "$t/funeos.refilled" ]; }; }; then
            crashnet $n
            n=${nmem:-$(num "$runs")}
        elif [ $fam = mt8590 ] && { [ $n -ge 3 ] || [ $c -ge 3 ]; }; then
            crashnet $n
            continue
        elif [ $n -ge 3 ]; then
            if devbin && devtrust; then
                say "n $n, dev binary, no recovery"
            else
                crashnet $n
            fi
        elif [ $mx -ge 3 ]; then
            crashnet $mx memory || { [ $fam != m500 ] && [ $fam != dx160 ]; } || continue
            [ $fam != mt8590 ] || continue
        fi
        if gl_fam && [ "$(num "$gls")" -ge 2 ]; then
            [ $fam != dx160 ] || menu_wait
            if rec_auto; then
                crashnet "$(num "$gls")" graphics
                continue
            elif { [ $fam = mt8590 ] || [ $fam = dx160 ]; } && slot player; then
                say "gl helper stuck $(num "$gls") times, player update"
                plfail "gl helper stuck twice, player update" "player update graphics stopped twice"
                slot player || rm -f "$gls" "$glb"
                continue
            elif [ $fam = mt8590 ] && cycled "$glb"; then
                say "gl helper stuck $(num "$gls") times, a power cycle since, count cleared"
                rm -f "$gls" "$glb"
            else
                say "gl helper stuck $(num "$gls") times in this build"
                crash_dead "gl helper stuck twice" "graphics stopped twice"
            fi
        fi
        if [ -n "$resc" ]; then
            rpass
            continue
        fi
        pbin=
        if slot player; then
            plpick || continue
        fi
        mode=normal
        if [ $safe1 = 1 ]; then
            mode=safe
            safe1=0
        fi
        rm -f "$t/funeos.stop" "$t/funeos.healthy" "$t/funeos.n0" "$t/funeos.poweroff" \
            "$t/funeos.recovery" "$t/funeos.older" "$t/funeos.armver" "$t/funeos.hb" "$t/funeos.memgate.exit" \
            "$t/funeos.home" "$t/funeos.reboot" \
            "$t/funeos.rtkill" "$t/funeos.rtkill.tmp" "$t/funeos.rescue" "$t/funeos.player" "$t/funeos.plgl" \
            "$t/funeos.scanned" "$t/funeos.deadend"
        [ $webkeep = 1 ] || rm -f "$t/funeos.web"
        webkeep=0
        { card_marked && mnt_opts "$asd" > /dev/null; } || rm -f "$t/funeos-rescue.card"
        seen_h=0
        seen_s=0
        rm -f "$d/crash.seen" "$d/rested"
        if ! put_n $((n + 1)); then
            data_stop || { nmem=$n; continue; }
            if slot player; then
                nmem=$n
                plfail "unit storage full" "unit storage full" full
                continue
            fi
            say "start count $nmem not written, counted for this boot alone"
        fi
        gadget
        if [ $fam = x1600 ] && [ $first = 1 ] && [ -z "$cown" ]; then
            rec card start
            card
            rec card end $?
        fi
        first=0
        { [ $fam != mt8590 ] || [ -f "$r/usr/libexec/funeos-web/funeos-web" ]; } && svc_strays
        for p in $(pidof adbd); do
            echo -1000 2> /dev/null > "/proc/$p/oom_score_adj"
        done
        bin=${pbin:-$r/usr/bin/funeos}
        if devbin; then
            devtrust say && bin=$d/dev/funeos
        elif [ $devsaid = 0 ] && devbad; then
            devrefused
        fi
        arg=
        [ $mode = safe ] && arg=--safe
        p=$(wc -c 2> /dev/null < "$log")
        [ "${p:-0}" -gt 262144 ] && mv -f "$log" "$log.1"
        if true >> "$log"; then [ "$log" = /dev/null ] || chmod 600 "$log" 2> /dev/null; else nolog; fi
        lp_found
        lp_undo
        dark_floor
        cpu_floor
        gpu_floor
        codec_trim
        pm_ship new
        (
            echo 0 2> /dev/null > "$r/proc/self/oom_score_adj" || exit 125
            FUNEOS_SYS=1
            FUNEOS_RUN_DIR=$t
            export FUNEOS_SYS FUNEOS_RUN_DIR
            if [ $fam = a105 ]; then
                FUNEOS_DATA_MODE=$amode
                FUNEOS_BOOT_MODE=normal
                case " $(cat "$r/proc/cmdline" 2> /dev/null) " in
                    *" androidboot.mode=charger "*) FUNEOS_BOOT_MODE=charger ;;
                esac
                export FUNEOS_DATA_MODE FUNEOS_BOOT_MODE
            fi
            if [ "$d" = "$t/data" ]; then
                FUNEOS_DATA_MODE=choice
                read -r s FUNEOS_DATA_LINE 2> /dev/null < "$t/funeos-data"
                FUNEOS_DATA_DIR=$d
                FUNEOS_DEV_DIR=$d/dev
                export FUNEOS_DATA_MODE FUNEOS_DATA_LINE FUNEOS_DATA_DIR FUNEOS_DEV_DIR
            fi
            exec "$bin" $arg
        ) 3>&- < /dev/null >> "$log" 2>&1 &
        child=$!
        rec funeos exec $child
        [ -e "$t/funeos.refilled" ] || wd_feed
        st=$(cs)
        hbs=0
        asked=0
        checked=0
        put "$lock/child" "$child"
        say "start $child $bin $arg n $((n + 1)) c $c"
        watch
        touch_pair
        rm -f "$lock/child"
        child=
        taint_check
        crash_take "$status" $((n + 1)) "$c"
        log_keep
        lp_undo
        dark_floor
        cpu_floor
        [ $fam != m500 ] || echo 0 2> /dev/null > "$r/proc/sys/walt/sched_boost" || say "scheduler boost not ended"
        gpu_floor
        { [ $fam != mt8590 ] || [ -f "$r/usr/libexec/funeos-web/funeos-web" ]; } && svc_strays
        [ -e "$lock/stop" ] && quit "exit $status, stopped"
        if [ $fam != m500 ] || [ ! -e "$t/funeos.poweroff" ]; then
            if gl_stuck; then
                if [ $fam = dx160 ] && [ -e "$t/funeos.poweroff" ]; then
                    gloff=1
                else
                    gl_restart
                fi
            fi
            if { [ $fam = mt8590 ] || [ $fam = m500 ]; } && [ -e "$t/gpuhung" ]; then
                [ -n "${dlogs:-}" ] || { dead_logs held && dlogs=1; }
                [ $fam != m500 ] || gl_count "the gpu hung"
                gl_restart "the gpu hung, $t/gpuhung set"
            fi
        fi
        if [ -e "$t/funeos.rescue" ]; then
            hand=
            [ "$(find "$t/funeos.rescue" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$t/funeos.rescue" ] &&
                hand=$(head -c 1024 "$t/funeos.rescue" 2> /dev/null | head -n 1)
            rm -f "$t/funeos.rescue"
            put_n 0
            [ $fam != dx160 ] || menu_wait
            if [ "${hand%% *}" = quiet ] && ! { [ $fam != ap80 ] && rescue_ok && data_up && hand_read "$hand"; }; then
                if rescue_ok && data_up; then
                    quiet_mark handoff "$hand"
                else
                    quiet_mark rescue "$hand"
                fi
                say "exit $status, quiet handoff ends, funeos starts again"
            elif rescue_ok; then
                resc=menu
                if [ $fam != ap80 ] && [ -n "$hand" ] && hand_read "$hand"; then
                    resc=$hent
                elif [ -n "$hand" ]; then
                    say "rescue handoff refused, the menu instead"
                fi
                if [ -n "$hq" ] && [ "$resc" != menu ]; then
                    say "exit $status, quiet handoff, rescue installs fune $hver"
                else
                    say "exit $status, rescue from the power menu${hent:+, $hent}"
                fi
            elif rec_ok; then
                rec_menu menu menu:recovery "exit $status, power menu"
                tell "recovery menu not opened, funeos starts again"
                rec_missed
            elif [ $fam = x1600 ]; then
                say "exit $status, rescue mark with no usable rescue"
                crash_dead "no rescue" "no recovery menu" "stopped"
            else
                say "exit $status, rescue mark with no rescue, funeos starts again"
            fi
            continue
        fi
        if { [ $fam = a105 ] || [ $fam = mt8590 ] || [ $fam = m500 ] || [ $fam = dx160 ]; } && [ -e "$t/funeos.plgl" ]; then
            gw=
            [ "$(find "$t/funeos.plgl" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$t/funeos.plgl" ] &&
                gw=$(head -c 1024 "$t/funeos.plgl" 2> /dev/null | head -n 1)
            rm -f "$t/funeos.plgl"
            case $gw in
                helper | init | exit | gpufail) ;;
                *)
                    say "player mark refused"
                    gw=helper
                    ;;
            esac
            if slot player; then
                plfail "player update graphics failed: $gw" "player update graphics failed"
                continue
            fi
            say "player mark with no slot"
        fi
        if { [ $fam = x1600 ] || [ $fam = a105 ] || [ $fam = mt8590 ] || [ $fam = m500 ] || [ $fam = ap80 ] ||
            [ $fam = dx160 ]; } &&
            [ -e "$t/funeos.player" ]; then
            hand=
            [ "$(find "$t/funeos.player" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$t/funeos.player" ] &&
                hand=$(head -c 1024 "$t/funeos.player" 2> /dev/null | head -n 1)
            rm -f "$t/funeos.player"
            if [ "$hand" = remove ]; then
                if plslot 30 remove user; then
                    put_n 0
                    put "$crashes" 0
                    put "$memx" 0
                    say "exit $status, player package removed"
                else
                    plfail "player update not removed${pline:+: $pline}" "player update not removed"
                fi
                continue
            fi
            case $fam:$hand in
                "a105:install "* | "a105:quiet "* | "a105:back "* | "mt8590:install "* | "mt8590:quiet "* | \
                    "mt8590:back "* | "m500:install "* | "m500:quiet "* | "m500:back "* | \
                    "ap80:install "* | "ap80:quiet "* | "ap80:back "* | \
                    "dx160:install "* | "dx160:quiet "* | "dx160:back "*)
                    put_n 0
                    plinstall "$hand"
                    continue
                    ;;
            esac
            say "exit $status, player mark refused"
        fi
        if [ -e "$t/funeos.recovery" ] && [ $fam = a105 ]; then
            o=
            [ "$(find "$t/funeos.older" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$t/funeos.older" ] &&
                [ "$(head -c 1024 "$t/funeos.older" 2> /dev/null | head -n 1)" = older ] && o=--older
            av=
            [ "$(find "$t/funeos.armver" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" = "$t/funeos.armver" ] &&
                av=$(head -c 1024 "$t/funeos.armver" 2> /dev/null | head -n 1)
            rm -f "$t/funeos.recovery" "$t/funeos.stop" "$t/funeos.older" "$t/funeos.armver"
            put_n 0
            f=$d/update/$board.upt
            [ -f "$f" ] || f=$asd/$board.upt
            why=$(($(wc -l < "$log") + 1))
            if [ -n "$av" ]; then
                arm update "$f" "exit $status" "$o" "$av"
            else
                echo "funeos-abrefill: arm refused: no version note" >> "$log"
            fi
            why=$(sed -n "$why,\$ s/^funeos-abrefill: arm refused: //p" "$log" | tail -n 1)
            put "$t/funeos.update" "arm${why:+ $why}"
            continue
        fi
        if [ -e "$t/funeos.recovery" ] && [ $fam = m500 ]; then
            put_n 0
            ul=
            read -r ul 2> /dev/null < "$lun"
            if [ -n "$ul" ]; then
                gate_msg "card exported" "usb storage on" "eject on the host first"
                quit "exit $status, recovery not taken, card exported"
            fi
            rm -f "$t/funeos.recovery" "$t/funeos.stop"
            say "exit $status, update armed, reboot"
            bounded sync || say "sync not done before the reboot"
            rec_reboot
        fi
        if [ -e "$t/funeos.recovery" ] && [ $fam = dx160 ]; then
            put_n 0
            ul=
            read -r ul 2> /dev/null < "$lun"
            if [ -n "$ul" ]; then
                gate_msg "card exported" "usb storage on" "eject on the host first"
                quit "exit $status, recovery not taken, card exported"
            fi
            rm -f "$t/funeos.stop"
            say "exit $status, recovery word"
            rec_word || tell "recovery word not written"
            rec_reboot
        fi
        if [ -e "$t/funeos.recovery" ] && [ $fam = mt8590 ]; then
            put_n 0
            say "exit $status, update armed, restart"
            card_close 30 recovery
            fix_card off
            rm -rf "$lock"
            dead_mark restart update
            mt_restart
            exit 0
        fi
        if [ -e "$t/funeos.recovery" ]; then
            put_n 0
            ul=
            read -r ul 2> /dev/null < "$lun"
            if [ -n "$ul" ]; then
                gate_msg "card exported" "usb storage on" "eject on the host first"
                quit "exit $status, recovery not taken, card exported"
            fi
            say "exit $status, recovery"
            recovery
            continue
        fi
        if [ -e "$t/funeos.poweroff" ] && [ $fam = mt8590 ]; then
            put_n 0
            say "exit $status, poweroff"
            card_close 30 poweroff
            fix_card off
            rm -rf "$lock"
            dead_mark poweroff menu
            mt_off
            exit 0
        fi
        if [ -e "$t/funeos.poweroff" ]; then
            put_n 0
            say "exit $status, poweroff"
            menu_stop
            [ $fam = a105 ] && [ $hbs = 1 ] && [ -z "$(norefill)" ] && true > "$t/funeos.userdown"
            rc=0
            card_close 30 poweroff || rc=$?
            fix_card off
            charge_on poweroff
            charge_rest
            rm -rf "$lock"
            [ $fam = a105 ] || wdt_stop
            line_test_back poweroff
            [ -z "${gloff:-}" ] || gl_off
            if { [ $rc = 1 ] && { [ $fam = x1600 ] || [ $fam = ap80 ]; }; } || [ $fam = m500 ]; then
                { [ $fam != x1600 ] && [ $fam != ap80 ]; } || bounded down_mark
                bounded "$r/usr/bin/funeos-syncfs" "$r/data"
                "$r/sbin/poweroff" -n -f
            else
                "$r/sbin/poweroff"
            fi
            exit 0
        fi
        if [ -e "$t/funeos.reboot" ] && [ $fam = a105 ] && { [ "$status" = 0 ] || [ $killed = 1 ]; }; then
            put_n 0
            say "exit $status, reboot"
            [ $hbs = 1 ] && [ -z "$(norefill)" ] && true > "$t/funeos.userdown"
            card_close 30 recovery
            fix_card cut
            rm -rf "$lock"
            "$r/sbin/reboot"
            exit 0
        fi
        if [ -e "$t/funeos.reboot" ] && [ $fam = a105 ]; then
            m=$(cat "$t/funeos.reboot" 2> /dev/null)
            rm -f "$t/funeos.reboot"
            if ! bounded "$r/usr/bin/funeos-abrefill" clear; then
                say "exit $status with a reboot mark${m:+ for $m}, bcb not cleared"
            elif [ "$m" = "boot android" ]; then
                say "exit $status with a reboot mark for boot android, bcb cleared, android stays default"
            else
                say "exit $status with a reboot mark${m:+ for $m}, bcb cleared"
            fi
        fi
        if [ -e "$lock/restart" ] || [ -e "$t/funeos.restart" ]; then
            say "exit $status, restart"
            continue
        fi
        [ -e "$t/funeos.stop" ] && quit "exit $status, stopped"
        if [ "$status" = 137 ] && [ $killed = 0 ] && [ $crec = 0 ] && [ -e "$t/funeos.rtkill" ]; then
            rtk=$((rtk + 1))
            say "rt bound kill counted, $rtk, $(cat "$t/funeos.rtkill" 2> /dev/null)"
        fi
        if [ -e "$t/funeos.memgate.exit" ]; then
            rm -f "$t/funeos.memgate.exit"
            mx=$((mx + 1))
            put "$memx" "$mx" || say "exit $status, m $mx not written"
            say "exit $status, memory gate, m $mx"
            [ $seen_h = 1 ] && webkeep=1
            continue
        fi
        c=$((c + 1))
        put "$crashes" "$c"
        if [ $killed = 1 ] && [ $dkill = 1 ]; then
            [ $seen_h = 0 ] && put_n $n
            say "exit $status, hang in D, c $c, not counted for the crash net"
        else
            [ $seen_h = 1 ] && webkeep=1
            say "exit $status, healthy $seen_h, c $c"
        fi
    done
}

ask() {
    true > "$lock/$1" || return 1
    kill -USR1 "$(cat "$lock/pid" 2>/dev/null)" 2>/dev/null
}

cs() {
    local u x
    read u x < /proc/uptime
    echo "${u%.*}${u#*.}"
}

launcher_gone() {
    local p t0
    p=$(cat "$lock/pid" 2>/dev/null)
    t0=$(cs)
    while [ -n "$p" ] && kill -0 "$p" 2>/dev/null; do
        [ $(($(cs) - t0)) -lt $(($1 * 100)) ] || return 1
        sleep 0.2
    done
    return 0
}

cmd_restart() {
    local i
    run_dir || { echo "funeos.sh: run dir $t not usable" >&2; exit 1; }
    if live_launcher; then
        if [ ! -e "$lock/stop" ]; then
            ask restart || exit 1
            exit 0
        fi
        launcher_gone 5 || { echo "funeos.sh: launcher still stopping" >&2; exit 1; }
    fi
    true > "$t/funeos.restart" || { put_n 0; put "$crashes" 0; put "$memx" 0; }
    nohup setsid -- sh "$0" > /dev/null 2>&1 < /dev/null &
    for i in 1 2 3 4 5 6 7 8 9 10; do
        sleep 1
        live_launcher && exit 0
    done
    echo "funeos.sh: no launcher" >&2
    exit 1
}

cmd_armed() {
    local q i=0 ask=$t/funeos.armgo no=$t/funeos.armno
    { [ $fam = dx160 ] || [ $fam = mt8590 ]; } || { echo "no image install on this player"; exit 2; }
    run_dir || { echo "run dir $t not usable"; exit 1; }
    live_launcher && [ ! -e "$lock/stop" ] || { echo "no launcher"; exit 1; }
    q=$(cat "$lock/child" 2> /dev/null)
    alive "$q" || { echo "no player runs"; exit 1; }
    case $(tr '\0' ' ' 2> /dev/null < "/proc/$q/cmdline") in
        *funeos-rescue*) echo "no player runs"; exit 1 ;;
    esac
    rm -f "$no"
    true > "$ask" || { echo "the player was not asked"; exit 1; }
    while [ $i -lt 45 ]; do
        sleep 1
        i=$((i + 1))
        live_launcher && [ ! -e "$no" ] || break
    done
    if mv "$ask" "$ask.off" 2> /dev/null; then
        rm -f "$ask.off"
        echo "the player did not answer"
        exit 1
    fi
    [ -e "$no" ] || sleep 1
    [ -e "$no" ] || exit 0
    read -r q 2> /dev/null < "$no"
    rm -f "$no"
    echo "${q:-the player refused}"
    exit 1
}

cmd_stop() {
    if live_launcher; then
        ask stop || exit 1
        launcher_gone 15 || { echo "funeos.sh: launcher still stopping" >&2; exit 1; }
    fi
    dlm_stop
    lp_undo || { echo "funeos.sh: screen off idle undo did not finish" >&2; exit 1; }
    dark_floor
    exit 0
}

cmd_shutdown() {
    local q i
    live_launcher || { { [ $fam != x1600 ] && [ $fam != ap80 ]; } || down_mark; menu_stop; exit 0; }
    put_n 0
    [ $fam = a105 ] && true > "$lock/down"
    q=$(cat "$lock/child" 2>/dev/null)
    ask stop
    menu_stop
    launcher_gone 5 && { put_n 0; alive "$q" || down_mark; exit 0; }
    vwait
    q=$(cat "$lock/child" 2>/dev/null)
    alive "$q" && { lp_quiet; kill -9 "$q" 2> /dev/null; }
    launcher_gone 1
    i=0
    while alive "$q" && [ $i -lt 25 ]; do
        sleep 0.2
        i=$((i + 1))
    done
    put_n 0
    alive "$q" || down_mark
    exit 0
}

case ${1:-} in
    '') launch ;;
    restart) data_pick; cmd_restart ;;
    stop) cmd_stop ;;
    shutdown) data_pick; cmd_shutdown ;;
    armed) data_pick; cmd_armed ;;
    rcard) cmd_rcard ;;
    dlm) shift; cmd_dlm "$@" ;;
    *) echo "usage: funeos.sh [restart|stop|shutdown|armed|rcard]" >&2; exit 2 ;;
esac
