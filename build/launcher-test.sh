#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
rootfs=$(realpath "$work/stock/rootfs")
qemu=$(command -v qemu-mipsel-static) || { echo "launcher-test: qemu-mipsel-static missing" >&2; exit 1; }
base=$(realpath -m "$work/launcher")
launcher=$repo/overlay/player/usr/bin/funeos.sh
s92=$repo/overlay/player/etc/init.d/S92_03_start_music_player
s40=$repo/overlay/player/etc/init.d/S40bt_init
fbt=$repo/overlay/player/usr/libexec/funeos-bt/funeos-bt
[[ -x $rootfs/bin/busybox ]] || { echo "launcher-test: no stock rootfs, run fw.sh unpack" >&2; exit 1; }

bb() {
    env -i HOME=/ FUNEOS_ROOT="$root" QEMU_LD_PREFIX="$rootfs" \
        PATH="$rootfs/bin:$rootfs/sbin:$rootfs/usr/bin:$rootfs/usr/sbin" \
        "$qemu" -L "$rootfs" "$rootfs/bin/busybox" sh "$@"
}

fake_player() {
    cat <<'EOF'
#!/bin/bash
PATH=/usr/bin:/bin
self=$(readlink -f "$0")
r=${self%/usr/bin/funeos}
r=${r%/data/funeos/dev/funeos}
t=$r/tmp
n=$(( $(cat "$r/ev/starts" 2>/dev/null || echo 0) + 1 ))
plan=$(sed -n "${n}p" "$r/plan")
[[ -n $plan ]] || plan=$(tail -n 1 "$r/plan")
up() { cut -d' ' -f1 /proc/uptime; }
echo "$n $self args=[$*] runs=$(cat "$r/data/funeos/runs" 2>/dev/null) c=$(cat "$t/funeos.crashes" 2>/dev/null) $plan" >> "$r/ev/starts.log"
echo $$ > "$r/ev/pid.$$"
echo "${FUNEOS_SYS:-}" > "$r/ev/sys.$n"
echo $n > "$r/ev/starts"
if [[ " $* " == *" --safe "* && -e $r/usr/libexec/funeos-bt/funeos-bt ]]; then
    "$QEMU_LD_PREFIX/bin/busybox" sh "$r/usr/libexec/funeos-bt/funeos-bt" stop
    echo "$(cut -d' ' -f1 /proc/uptime) funeos $n safe stop rc $?" >> "$r/ev/bt.log"
fi
trap 'echo "$n term $(up)" >> "$r/ev/events"; : > "$t/funeos.stop"; : > "$r/data/funeos/clean"; rm -f "$r/ev/pid.$$"; exit 0' TERM
seq=0
hb=1
beat() {
    if ((hb)); then
        seq=$((seq + 1))
        echo $seq > "$t/funeos.hb.tmp" && mv "$t/funeos.hb.tmp" "$t/funeos.hb"
    fi
}
tick() { beat; sleep 1 & wait $!; }
set -- $plan
while (($#)); do
    case $1 in
        nohb) hb=0 ;;
        healthy) : > "$t/funeos.healthy" ;;
        wait) for ((i = 0; i < $2; i++)); do tick; done; shift ;;
        run) while :; do tick; done ;;
        hang) echo "$n hang $(up)" >> "$r/ev/events"; hb=0; while :; do tick; done ;;
        ignoreterm) trap '' TERM ;;
        segv) rm -f "$r/ev/pid.$$"; kill -SEGV $$ ;;
        exit) rm -f "$r/ev/pid.$$"; exit "$2" ;;
        pwcrash) : > "$t/funeos.poweroff"; rm -f "$r/ev/pid.$$"; kill -SEGV $$ ;;
        recovery) : > "$t/funeos.recovery"; : > "$t/funeos.stop"; rm -f "$r/ev/pid.$$"; exit 0 ;;
        poweroff)
            : > "$t/funeos.poweroff"
            : > "$t/funeos.stop"
            for ((i = 0; i < 30; i++)); do
                [[ -e $t/funeos.n0 ]] && break
                sleep 0.1
            done
            echo "$n poweroff n0=$([[ -e $t/funeos.n0 ]] && echo 1 || echo 0) runs=$(cat "$r/data/funeos/runs")" >> "$r/ev/events"
            rm -f "$r/ev/pid.$$"
            exit 0
            ;;
    esac
    shift
done
rm -f "$r/ev/pid.$$"
EOF
}

fake_bt() {
    cat <<'EOF'
#!/bin/bash
PATH=/usr/bin:/bin
self=$(readlink -f "$0")
name=${self##*/}
r=${self%/usr/bin/$name}
r=${r%/usr/libexec/funeos-bt/$name}
log() { echo "$(cut -d' ' -f1 /proc/uptime) $name $*" >> "$r/ev/bt.log"; }
rf() { cat "$r/sys/class/rfkill/rfkill0/state"; }
delay() { [[ -r $r/ev/delay.$name ]] && sleep "$(cat "$r/ev/delay.$name")"; }
case $name in
    bt_init)
        log "run rfkill $(rf)"
        delay
        echo 1 > "$r/sys/class/rfkill/rfkill0/state"
        : > "$r/tmp/bt_init_ok"
        log done
        exit 0
        ;;
    bt_done|bt_aptx_init)
        log run
        exit 0
        ;;
    sa_config)
        [[ $1 == bt_addr ]] && echo 02:11:22:33:44:55
        [[ $1 == bt_csr_name ]] && echo 6948 6964 737a 4120 3850 0030
        exit 0
        ;;
    bccmd)
        log "psload rfkill $(rf)"
        delay
        exit "$(cat "$r/ev/rc.bccmd" 2>/dev/null || echo 0)"
        ;;
esac
log "start $$ $*"
trap 'log "term $$"; [[ $name == hciattach ]] && rmdir "$r/sys/class/bluetooth/hci0" 2>/dev/null; exit 0' TERM
delay
case $name in
    dbus-daemon)
        mkdir -p "$r/var/run/dbus"
        (cd "$r/var/run/dbus" && python3 -c 'import socket; socket.socket(socket.AF_UNIX).bind("system_bus_socket")')
        ;;
    hciattach)
        mkdir -p "$r/sys/class/bluetooth/hci0"
        ;;
esac
while :; do sleep 1 & wait $!; done
EOF
}

bt_root() {
    local f
    mkdir -p "$root"/usr/libexec/funeos-bt "$root"/usr/share/funeos "$root"/etc/funeos-bt \
        "$root"/sys/class/rfkill/rfkill0 "$root"/sys/class/bluetooth "$root"/var/run "$root"/usr/resource "$root"/dev
    cp "$fbt" "$root/usr/libexec/funeos-bt/funeos-bt"
    cp "$repo/overlay/player/usr/share/funeos/stockrule.sh" "$root/usr/share/funeos/"
    cp "$repo/overlay/player/etc/funeos-bt/main.conf.in" "$repo/overlay/player/etc/funeos-bt/system.conf" \
        "$root/etc/funeos-bt/"
    cp "$s40" "$root/etc/init.d/S40"
    cp "$rootfs/etc/csr8811.psr" "$root/etc/csr8811.psr"
    : > "$root/usr/resource/bt_name"
    echo 0 > "$root/sys/class/rfkill/rfkill0/state"
    for f in usr/bin/dbus-daemon usr/bin/bccmd usr/bin/hciattach usr/bin/bt_init usr/bin/bt_done usr/bin/bt_aptx_init \
        usr/bin/sa_config usr/libexec/funeos-bt/bluetoothd usr/libexec/funeos-bt/bluealsad; do
        fake_bt > "$root/$f"
        chmod 755 "$root/$f"
    done
}

fbt_run() {
    bb "$root/usr/libexec/funeos-bt/funeos-bt" "$@"
}

btlog() { cat "$root/ev/bt.log" 2>/dev/null; }
btcount() { btlog | grep -c -- "$1"; }
rfk() { cat "$root/sys/class/rfkill/rfkill0/state"; }
btpid() { cut -d' ' -f1 "$root/tmp/funeos-bt/$1.pid" 2>/dev/null; }
bt_up() { [[ -e $root/tmp/funeos-bt.ok ]] && alive "$(btpid bluetoothd)"; }
bt_down() {
    local n
    for n in bus hciattach bluetoothd bluealsad; do
        [[ -e $root/tmp/funeos-bt/$n.pid ]] && return 1
    done
    [[ ! -e $root/tmp/funeos-bt.ok && $(rfk) == 0 && ! -e $root/var/run/dbus/system_bus_socket ]]
}
bt_fakes() { pgrep -f "$root/usr/(bin/(dbus-daemon|hciattach)|libexec/funeos-bt/(bluetoothd|bluealsad))" | wc -l; }
order() { btlog | awk -v a="$1" -v b="$2" 'index($0, a) && !x {x = NR} index($0, b) {y = NR} END {exit !(x && y && x < y)}'; }
holder() {
    bash -c 'exec -a funeos-bt-holder sleep 100' &
    holder_pid=$!
    mkdir -p "$root/tmp/funeos-bt.lock"
    echo $holder_pid > "$root/tmp/funeos-bt.lock/pid"
}


fake_poweroff() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/sbin/poweroff}
cut -d' ' -f1 /proc/uptime >> "$r/ev/poweroff"
EOF
}

fake_reboot() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/sbin/reboot}
echo "$(cat "$r/proc/jz/reset/reset" 2>/dev/null)" >> "$r/ev/reboot"
EOF
}

fake_stock() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/bin/hiby_player.sh}
echo "$$ lun=[$(cat "$r/sys/class/android_usb/android0/f_mass_storage/lun/file")] sd0=$([[ -d $r/mnt/sd_0 ]] && echo 1 || echo 0)" >> "$r/ev/stock.log"
exec sleep 600
EOF
}

mkroot() {
    root=$base/$1
    rm -rf "$root"
    mkdir -p "$root"/{tmp,data/funeos,usr/bin,sbin,ev,etc/init.d,proc/jz/reset,mnt}
    local gd=$root/sys/class/android_usb/android0
    mkdir -p "$gd/f_mass_storage/lun" "$root/sys/class/power_supply/usb"
    echo mass_storage,adb > "$gd/functions"
    echo 1 > "$gd/enable"
    echo CONFIGURED > "$gd/state"
    : > "$root/proc/mounts"
    : > "$gd/f_mass_storage/lun/file"
    echo 1 > "$root/sys/class/power_supply/usb/online"
    fake_player > "$root/usr/bin/funeos"
    fake_stock > "$root/usr/bin/hiby_player.sh"
    fake_poweroff > "$root/sbin/poweroff"
    fake_reboot > "$root/sbin/reboot"
    chmod 755 "$root/usr/bin/funeos" "$root/usr/bin/hiby_player.sh" "$root/sbin/poweroff" "$root/sbin/reboot"
    sed "s|/usr/bin/funeos.sh|sh $launcher|" "$s92" > "$root/etc/init.d/S92"
    printf '%s\n' "${2:-run}" > "$root/plan"
    bt_root
    fails=()
}

plan() { printf '%s\n' "$@" > "$root/plan"; }
setn() { echo "$1" > "$root/data/funeos/runs"; }
setc() { echo "$1" > "$root/tmp/funeos.crashes"; }
runs() { cat "$root/data/funeos/runs" 2>/dev/null || echo missing; }
crashes() { cat "$root/tmp/funeos.crashes" 2>/dev/null || echo 0; }
starts() { cat "$root/ev/starts" 2>/dev/null || echo 0; }
lockpid() { cat "$root/tmp/funeos.launcher.lock/pid" 2>/dev/null; }
alive() { [[ -n ${1:-} ]] && kill -0 "$1" 2>/dev/null && [[ $(awk '{print $3}' "/proc/$1/stat" 2>/dev/null) != Z ]]; }
fakes() {
    local f n=0
    for f in "$root"/ev/pid.*; do
        [[ -e $f ]] && alive "$(cat "$f")" && n=$((n + 1))
    done
    echo $n
}
stocked() { [[ -s $root/ev/stock.log ]]; }
uptime_now() { cut -d' ' -f1 /proc/uptime; }

launch() {
    (bb "$launcher" >> "$root/ev/launcher.out" 2>&1 &)
}

until_true() {
    local to=$1 i
    shift
    for ((i = 0; i < to * 10; i++)); do
        "$@" && return 0
        sleep 0.1
    done
    return 1
}

starts_ge() { (($(starts) >= $1)); }
runs_is() { [[ $(runs) == "$1" ]]; }
not_alive() { ! alive "$1"; }
no_lock() { [[ ! -e $root/tmp/funeos.launcher.lock ]]; }

expect() {
    local what=$1
    shift
    "$@" || fails+=("$what")
}
eq() { [[ $1 == "$2" ]]; }

reap() {
    local f p
    p=$(lockpid)
    [[ -n $p ]] && kill -9 "$p" 2>/dev/null
    for f in "$root"/ev/pid.*; do
        [[ -e $f ]] && kill -9 "$(cat "$f")" 2>/dev/null
        rm -f "$f"
    done
    pkill -9 -f "$root/" 2>/dev/null
    sleep 0.3
}

new_boot() {
    reap
    rm -rf "$root/tmp"
    mkdir -p "$root/tmp"
}

started_with() {
    sed -n "${1}p" "$root/ev/starts.log"
}

finish() {
    reap
    if ((${#fails[@]})); then
        printf 'FAIL %s: %s\n' "$1" "$(IFS=';'; echo "${fails[*]}")" > "$base/results/$1"
    else
        echo "PASS $1" > "$base/results/$1"
    fi
}

t_row_stock_marker() {
    mkroot row_stock_marker
    setn 1
    setc 2
    : > "$root/data/funeos/stock"
    launch
    expect "stock started" until_true 8 stocked
    expect "no funeos start" eq "$(starts)" 0
    expect "n 1" eq "$(runs)" 1
    expect "c 2" eq "$(crashes)" 2
    expect "lock mode stock" eq "$(cat "$root/tmp/funeos.launcher.lock/mode")" stock
    expect "lock pid is stock" eq "$(lockpid)" "$(cut -d' ' -f1 "$root/ev/stock.log")"
    finish row_stock_marker
}

t_row_normal() {
    mkroot row_normal
    setn 1
    setc 4
    launch
    expect "started" until_true 8 starts_ge 1
    expect "n 2 at start" eq "$(runs)" 2
    expect "c 4" eq "$(crashes)" 4
    expect "no --safe, /usr/bin" eq "$(started_with 1 | cut -d' ' -f2,3)" "$root/usr/bin/funeos args=[]"
    finish row_normal
}

t_row_safe_n2() {
    mkroot row_safe_n2
    setn 2
    launch
    expect "started" until_true 8 starts_ge 1
    expect "--safe" eq "$(started_with 1 | cut -d' ' -f3)" "args=[--safe]"
    expect "n 3" eq "$(runs)" 3
    finish row_safe_n2
}

t_row_safe_c() {
    local c
    mkroot row_safe_c
    for c in 5 7; do
        new_boot
        rm -f "$root/ev/starts" "$root/ev/starts.log"
        setn 0
        setc $c
        launch
        expect "c $c started" until_true 8 starts_ge 1
        expect "c $c --safe" eq "$(started_with 1 | cut -d' ' -f3)" "args=[--safe]"
        expect "c $c n 1" eq "$(runs)" 1
    done
    finish row_safe_c
}

t_row_stock_n3() {
    mkroot row_stock_n3
    setn 3
    launch
    expect "stock" until_true 8 stocked
    expect "n 3" eq "$(runs)" 3
    new_boot
    rm -f "$root/ev/stock.log"
    launch
    expect "stock next boot" until_true 8 stocked
    expect "no start" eq "$(starts)" 0
    expect "n 3 next boot" eq "$(runs)" 3
    finish row_stock_n3
}

t_row_stock_c8() {
    mkroot row_stock_c8
    setn 0
    setc 8
    launch
    expect "stock" until_true 8 stocked
    expect "n 0" eq "$(runs)" 0
    expect "c 8" eq "$(crashes)" 8
    new_boot
    launch
    expect "next boot starts funeos" until_true 8 starts_ge 1
    expect "next boot normal" eq "$(started_with 1 | cut -d' ' -f3)" "args=[]"
    finish row_stock_c8
}

t_row_healthy() {
    mkroot row_healthy "wait 1 healthy run"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "n0 marker" until_true 8 test -e "$root/tmp/funeos.n0"
    expect "n 0 after healthy" eq "$(runs)" 0
    expect "funeos still runs" eq "$(fakes)" 1
    finish row_healthy
}

t_row_shutdown() {
    local t0 t1 p
    mkroot row_shutdown
    setn 1
    timeout 3 env -i HOME=/ FUNEOS_ROOT="$root" QEMU_LD_PREFIX="$rootfs" \
        PATH="$rootfs/bin:$rootfs/sbin:$rootfs/usr/bin:$rootfs/usr/sbin" \
        "$qemu" -L "$rootfs" "$rootfs/bin/busybox" sh "$root/etc/init.d/S92" start
    expect "S92 start exits 0 within 3 s" eq $? 0
    expect "started" until_true 8 starts_ge 1
    expect "n 2 at start" eq "$(runs)" 2
    p=$(cat "$root"/ev/pid.*)
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S92" stop
    t1=$(date +%s.%N)
    expect "funeos gone when S92 stop returns" not_alive "$p"
    expect "n 0 when S92 stop returns" eq "$(runs)" 0
    expect "stop marker" test -e "$root/tmp/funeos.stop"
    expect "clean marker" test -e "$root/data/funeos/clean"
    expect "S92 stop under 6 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 6)}'
    sleep 4
    expect "no restart after stop" eq "$(starts)" 1
    expect "launcher ended" no_lock
    expect "n 0 after" eq "$(runs)" 0
    finish row_shutdown
}

t_shutdown_kill() {
    local t0 t1 p
    mkroot shutdown_kill "ignoreterm run"
    launch
    expect "started" until_true 8 starts_ge 1
    p=$(cat "$root"/ev/pid.*)
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S92" stop
    t1=$(date +%s.%N)
    expect "funeos killed" not_alive "$p"
    expect "n 0" eq "$(runs)" 0
    expect "returns in 5 to 7 s" awk -v a="$t0" -v b="$t1" 'BEGIN {d = b - a; exit !(d >= 5 && d < 7)}'
    sleep 4
    expect "no restart" eq "$(starts)" 1
    finish shutdown_kill
}

t_row_poweroff() {
    mkroot row_poweroff "wait 2 poweroff"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "launcher ended" until_true 12 no_lock
    expect "n0 seen before poweroff, n 0" grep -q "poweroff n0=1 runs=0" "$root/ev/events"
    expect "n 0" eq "$(runs)" 0
    until_true 3 test -s "$root/ev/poweroff"
    expect "poweroff run once" eq "$(wc -l < "$root/ev/poweroff" 2>/dev/null)" 1
    sleep 3
    expect "no new start" eq "$(starts)" 1
    finish row_poweroff
}

t_row_recovery() {
    mkroot row_recovery "wait 2 recovery"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "launcher ended" until_true 12 no_lock
    expect "n 0" eq "$(runs)" 0
    expect "reboot run" until_true 4 test -s "$root/ev/reboot"
    expect "reboot run once into recovery" eq "$(cat "$root/ev/reboot" 2>/dev/null)" recovery
    expect "no poweroff" test ! -e "$root/ev/poweroff"
    sleep 3
    expect "no new start" eq "$(starts)" 1
    finish row_recovery
}

t_poweroff_crash() {
    mkroot poweroff_crash "wait 2 pwcrash"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "poweroff after a crash past the marker" until_true 12 test -s "$root/ev/poweroff"
    expect "launcher ended" until_true 4 no_lock
    expect "n 0" eq "$(runs)" 0
    expect "c not raised" eq "$(crashes)" 0
    sleep 3
    expect "no new start" eq "$(starts)" 1
    finish poweroff_crash
}

t_poweroff_stale() {
    mkroot poweroff_stale
    plan "wait 1 segv" "run"
    : > "$root/tmp/funeos.poweroff"
    launch
    expect "second start" until_true 10 starts_ge 2
    expect "a marker from before the start is deleted" test ! -e "$root/ev/poweroff"
    expect "c 1" eq "$(crashes)" 1
    finish poweroff_stale
}

t_sys_env() {
    mkroot sys_env
    launch
    expect "started" until_true 8 starts_ge 1
    expect "FUNEOS_SYS=1" eq "$(cat "$root/ev/sys.1")" 1
    finish sys_env
}

t_row_stop_cmd() {
    mkroot row_stop_cmd
    launch
    expect "started" until_true 8 starts_ge 1
    bb "$launcher" stop
    expect "launcher ended" until_true 8 no_lock
    expect "n 0" eq "$(runs)" 0
    sleep 3
    expect "no new start" eq "$(starts)" 1
    finish row_stop_cmd
}

t_row_term_running() {
    local p t0 t1
    mkroot row_term_running
    launch
    expect "started" until_true 8 starts_ge 1
    p=$(lockpid)
    sleep 1
    t0=$(date +%s.%N)
    kill -TERM "$p"
    until_true 3 not_alive "$p"
    t1=$(date +%s.%N)
    expect "launcher ends within 1 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 1)}'
    expect "funeos got TERM" until_true 3 grep -q "term" "$root/ev/events"
    expect "n unchanged 1" eq "$(runs)" 1
    sleep 3
    expect "no new start" eq "$(starts)" 1
    finish row_term_running
}

t_row_term_stockwait() {
    local p t0 t1
    mkroot row_term_stockwait
    setn 3
    echo /dev/mmcblk0p1 > "$root/sys/class/android_usb/android0/f_mass_storage/lun/file"
    launch
    expect "stock wait" until_true 8 test -e "$root/tmp/funeos.launcher.lock/mode"
    sleep 1
    p=$(lockpid)
    t0=$(date +%s.%N)
    kill -TERM "$p"
    until_true 3 not_alive "$p"
    t1=$(date +%s.%N)
    expect "launcher ends within 1 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 1)}'
    expect "n 3" eq "$(runs)" 3
    expect "stock not started" test ! -e "$root/ev/stock.log"
    finish row_term_stockwait
}

t_row_restart() {
    mkroot row_restart
    setn 1
    setc 3
    launch
    expect "started" until_true 8 starts_ge 1
    bb "$launcher" restart
    expect "restart exit 0" eq $? 0
    expect "second start" until_true 10 starts_ge 2
    expect "first got TERM" grep -q "^1 term" "$root/ev/events"
    expect "n 1 at second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "c 0" eq "$(crashes)" 0
    expect "one funeos" eq "$(fakes)" 1
    finish row_restart
}

t_row_end_after_healthy() {
    mkroot row_end_after_healthy
    plan "healthy wait 3 segv" "run"
    setn 1
    launch
    expect "second start" until_true 12 starts_ge 2
    expect "n 1 at second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "c 1" eq "$(crashes)" 1
    finish row_end_after_healthy
}

end_before() {
    local name=$1 first=$2 to=$3
    mkroot "$name"
    plan "$first" "run"
    setn 0
    launch
    expect "second start" until_true "$to" starts_ge 2
    expect "n 2 at second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=2"
    expect "c 1" eq "$(crashes)" 1
    finish "$name"
}

t_row_crash() { end_before row_crash "wait 1 segv" 10; }
t_row_exit0() { end_before row_exit0 "wait 1 exit 0" 10; }
t_row_exit3() { end_before row_exit3 "wait 1 exit 3" 10; }
t_row_hb_kill() { end_before row_hb_kill "wait 2 hang" 25; }

t_row_hard_cut() {
    mkroot row_hard_cut "healthy run"
    setn 2
    setc 6
    launch
    expect "n 0 after healthy" until_true 8 runs_is 0
    new_boot
    launch
    expect "started next boot" until_true 8 starts_ge 2
    expect "n 1, c 0, normal" eq "$(started_with 2 | cut -d' ' -f3-5)" "args=[] runs=1 c="
    finish row_hard_cut
}

t_row_rm() {
    mkroot row_rm
    setn 5
    launch
    expect "sticky stock" until_true 8 stocked
    new_boot
    rm -f "$root/data/funeos/runs"
    launch
    expect "rm runs: funeos" until_true 8 starts_ge 1
    expect "rm runs: n 1" eq "$(runs)" 1
    new_boot
    : > "$root/data/funeos/stock"
    rm -f "$root/ev/stock.log"
    launch
    expect "stock marker: stock" until_true 8 stocked
    new_boot
    rm -f "$root/data/funeos/stock"
    launch
    expect "rm stock: funeos" until_true 8 starts_ge 2
    finish row_rm
}

t_walk_crash_5s() {
    mkroot walk_crash_5s "wait 1 segv"
    launch
    expect "stock on 4th start" until_true 30 stocked
    expect "3 funeos starts" eq "$(starts)" 3
    expect "start 1 normal n 1" eq "$(started_with 1 | cut -d' ' -f3,4)" "args=[] runs=1"
    expect "start 2 normal n 2" eq "$(started_with 2 | cut -d' ' -f3,4)" "args=[] runs=2"
    expect "start 3 safe n 3" eq "$(started_with 3 | cut -d' ' -f3,4)" "args=[--safe] runs=3"
    expect "n 3" eq "$(runs)" 3
    finish walk_crash_5s
}

t_walk_reboot_loop() {
    local b
    mkroot walk_reboot_loop
    for b in 1 2 3; do
        new_boot
        launch
        expect "boot $b start" until_true 8 starts_ge $b
        sleep 1
    done
    new_boot
    launch
    expect "boot 4 stock" until_true 8 stocked
    expect "boot 3 safe" eq "$(started_with 3 | cut -d' ' -f3)" "args=[--safe]"
    expect "n 3" eq "$(runs)" 3
    finish walk_reboot_loop
}

t_walk_crash_after_healthy() {
    local i
    mkroot walk_crash_after_healthy "healthy wait 1 segv"
    launch
    expect "stock on 9th start" until_true 60 stocked
    expect "8 funeos starts" eq "$(starts)" 8
    for i in 1 2 3 4 5; do
        expect "start $i normal n 1" eq "$(started_with $i | cut -d' ' -f3,4)" "args=[] runs=1"
    done
    for i in 6 7 8; do
        expect "start $i safe n 1" eq "$(started_with $i | cut -d' ' -f3,4)" "args=[--safe] runs=1"
    done
    expect "c 8" eq "$(crashes)" 8
    new_boot
    plan run
    launch
    expect "next boot normal" until_true 8 starts_ge 9
    expect "next boot normal args" eq "$(started_with 9 | cut -d' ' -f3)" "args=[]"
    finish walk_crash_after_healthy
}

t_walk_poweroff_20s() {
    mkroot walk_poweroff_20s "wait 20 poweroff"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "launcher ended" until_true 35 no_lock
    expect "n 0" eq "$(runs)" 0
    finish walk_poweroff_20s
}

t_walk_three_shutdowns() {
    local b
    mkroot walk_three_shutdowns
    for b in 1 2 3; do
        new_boot
        bb "$root/etc/init.d/S92" start
        expect "boot $b start" until_true 8 starts_ge $b
        expect "boot $b n 1" eq "$(runs)" 1
        bb "$root/etc/init.d/S92" stop
        expect "boot $b n 0" eq "$(runs)" 0
    done
    new_boot
    launch
    expect "boot 4 normal" until_true 8 starts_ge 4
    expect "boot 4 n 1" eq "$(started_with 4 | cut -d' ' -f3,4)" "args=[] runs=1"
    finish walk_three_shutdowns
}

t_walk_stock_restart() {
    mkroot walk_stock_restart
    launch
    expect "started" until_true 8 starts_ge 1
    : > "$root/data/funeos/stock"
    bb "$launcher" restart
    expect "stock" until_true 10 stocked
    expect "no second start" eq "$(starts)" 1
    finish walk_stock_restart
}

t_walk_stock_lun_wait() {
    local out
    mkroot walk_stock_lun_wait
    setn 3
    local lunf=$root/sys/class/android_usb/android0/f_mass_storage/lun/file
    echo /dev/mmcblk0p1 > "$lunf"
    launch
    expect "stock wait" until_true 8 test -e "$root/tmp/funeos.launcher.lock/mode"
    bb "$root/etc/init.d/S92" stop
    expect "shutdown leaves n 3" eq "$(runs)" 3
    out=$(bb "$launcher" restart 2>&1)
    expect "restart refused" eq "$out" "funeos.sh: stock mode, restart refused"
    sleep 3
    expect "still waiting" test ! -e "$root/ev/stock.log"
    echo 0 > "$root/sys/class/power_supply/usb/online"
    expect "stock after unplug" until_true 10 stocked
    expect "lun cleared before stock" grep -q "lun=\[\]" "$root/ev/stock.log"
    expect "n 3" eq "$(runs)" 3
    finish walk_stock_lun_wait
}

stock_wait() {
    mkroot "$1"
    setn 3
    echo /dev/mmcblk0 > "$root/sys/class/android_usb/android0/f_mass_storage/lun/file"
    launch
    until_true 8 test -e "$root/tmp/funeos.launcher.lock/mode"
}

t_stock_wait_online() {
    local t0 t1
    stock_wait stock_wait_online
    echo 0 > "$root/sys/class/power_supply/usb/online"
    sleep 3
    echo 1 > "$root/sys/class/power_supply/usb/online"
    sleep 5
    expect "online 0 under 3 polls keeps waiting" test ! -e "$root/ev/stock.log"
    t0=$(date +%s.%N)
    echo 0 > "$root/sys/class/power_supply/usb/online"
    expect "online 0 on 3 polls: stock" until_true 12 stocked
    t1=$(date +%s.%N)
    expect "after 4 to 8 s" awk -v a="$t0" -v b="$t1" 'BEGIN {d = b - a; exit !(d >= 4 && d <= 8)}'
    expect "lun cleared" grep -q "lun=\[\]" "$root/ev/stock.log"
    finish stock_wait_online
}

t_stock_wait_disconnected() {
    stock_wait stock_wait_disconnected
    echo DISCONNECTED > "$root/sys/class/android_usb/android0/state"
    sleep 3
    echo CONFIGURED > "$root/sys/class/android_usb/android0/state"
    sleep 5
    expect "DISCONNECTED under 3 polls keeps waiting" test ! -e "$root/ev/stock.log"
    echo DISCONNECTED > "$root/sys/class/android_usb/android0/state"
    expect "DISCONNECTED on 3 polls with online 1: stock" until_true 12 stocked
    expect "lun cleared" grep -q "lun=\[\]" "$root/ev/stock.log"
    finish stock_wait_disconnected
}

t_stock_wait_eject() {
    stock_wait stock_wait_eject
    sleep 3
    expect "still waiting" test ! -e "$root/ev/stock.log"
    : > "$root/sys/class/android_usb/android0/f_mass_storage/lun/file"
    expect "empty lun on one poll: stock" until_true 4 stocked
    finish stock_wait_eject
}

t_stock_stray() {
    mkroot stock_stray
    setn 3
    mkdir "$root/mnt/sd_0"
    launch
    expect "stock" until_true 8 stocked
    expect "empty stray /mnt/sd_0 removed before stock" grep -q "sd0=0" "$root/ev/stock.log"
    new_boot
    rm -f "$root/ev/stock.log"
    mkdir -p "$root/mnt/sd_0"
    echo "/dev/mmcblk0p1 /mnt/sd_0 vfat rw 0 0" > "$root/proc/mounts"
    launch
    expect "stock again" until_true 8 stocked
    expect "a mounted /mnt/sd_0 is kept" grep -q "sd0=1" "$root/ev/stock.log"
    : > "$root/proc/mounts"
    new_boot
    rm -f "$root/ev/stock.log"
    echo x > "$root/mnt/sd_0/f"
    launch
    expect "stock with a non empty one" until_true 8 stocked
    expect "a non empty one is left" test -e "$root/mnt/sd_0/f"
    finish stock_stray
}

t_stale_lock() {
    local lp op
    mkroot stale_lock
    launch
    expect "started" until_true 8 starts_ge 1
    lp=$(lockpid)
    op=$(cat "$root"/ev/pid.*)
    kill -9 "$lp"
    sleep 0.5
    expect "orphan alive" alive "$op"
    bb "$launcher" restart
    expect "second start" until_true 10 starts_ge 2
    expect "orphan killed" not_alive "$op"
    sleep 2
    expect "one funeos" eq "$(fakes)" 1
    expect "new lock pid live" alive "$(lockpid)"
    expect "stale dirs removed" eq "$(ls -d "$root"/tmp/funeos.launcher.lock.stale.* 2>/dev/null | wc -l)" 0
    finish stale_lock
}

t_concurrent_restart() {
    mkroot concurrent_restart
    bb "$launcher" restart &
    bb "$launcher" restart &
    wait
    sleep 6
    expect "one start" eq "$(starts)" 1
    expect "one funeos" eq "$(fakes)" 1
    expect "launcher live" alive "$(lockpid)"
    expect "one launcher process" eq "$(pgrep -f "$launcher\$" | while read -r p; do grep -qz "FUNEOS_ROOT=$root\$" "/proc/$p/environ" 2>/dev/null && echo "$p"; done | wc -l)" 1
    finish concurrent_restart
}

t_fifo_guard() {
    mkroot fifo_guard
    launch
    expect "started" until_true 8 starts_ge 1
    rm -f "$root/tmp/funeos.tick"
    : > "$root/tmp/funeos.tick"
    sleep 16
    expect "no kill" eq "$(starts)" 1
    expect "funeos runs" eq "$(fakes)" 1
    finish fifo_guard
}

t_poll_timing() {
    local h k
    mkroot poll_timing "wait 3 hang"
    launch
    expect "killed and restarted" until_true 25 starts_ge 2
    h=$(awk '/hang/ {print $3}' "$root/ev/events")
    k=$(awk '/no heartbeat/ {print $1; exit}' "$root/tmp/funeos.log")
    expect "kill 5 polls after last beat (9 to 13 s, got $h to $k)" awk -v a="$h" -v b="$k" 'BEGIN {d = b - a; exit !(d >= 9 && d <= 13)}'
    finish poll_timing
}

t_first_hb_timing() {
    local s k
    mkroot first_hb_timing "nohb run"
    launch
    expect "killed and restarted" until_true 35 starts_ge 2
    s=$(awk '/start/ {print $1; exit}' "$root/tmp/funeos.log")
    k=$(awk '/no heartbeat/ {print $1; exit}' "$root/tmp/funeos.log")
    expect "kill 10 polls after start (19 to 24 s, got $s to $k)" awk -v a="$s" -v b="$k" 'BEGIN {d = b - a; exit !(d >= 19 && d <= 24)}'
    expect "c 1" eq "$(crashes)" 1
    finish first_hb_timing
}

t_sigstop() {
    local p
    mkroot sigstop
    launch
    expect "started" until_true 8 starts_ge 1
    sleep 2
    p=$(cat "$root"/ev/pid.*)
    kill -STOP "$p"
    expect "stopped funeos killed, restarted" until_true 20 starts_ge 2
    expect "old one gone" not_alive "$p"
    expect "c 1" eq "$(crashes)" 1
    finish sigstop
}

t_fifo_rc0() {
    local w
    mkroot fifo_rc0 "wait 1 hang"
    launch
    expect "started" until_true 8 starts_ge 1
    (while :; do echo x > "$root/tmp/funeos.tick"; sleep 0.5; done) &
    w=$!
    sleep 16
    expect "rc 0 polls not counted" eq "$(starts)" 1
    kill "$w"
    expect "killed once rc 1 polls resume" until_true 16 starts_ge 2
    finish fifo_rc0
}

t_gadget() {
    local gd
    mkroot gadget
    gd=$root/sys/class/android_usb/android0
    echo uac > "$gd/functions"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "functions restored" eq "$(cat "$gd/functions")" mass_storage,adb
    expect "vid" eq "$(cat "$gd/idVendor")" 18d1
    expect "pid" eq "$(cat "$gd/idProduct")" d002
    expect "enabled" eq "$(cat "$gd/enable")" 1
    reap
    echo mass_storage,adb > "$gd/functions"
    echo /dev/mmcblk0p1 > "$gd/f_mass_storage/lun/file"
    rm -f "$gd/idVendor"
    launch
    expect "second start" until_true 8 starts_ge 2
    expect "lun kept while adb" eq "$(cat "$gd/f_mass_storage/lun/file")" /dev/mmcblk0p1
    expect "gadget untouched" test ! -e "$gd/idVendor"
    reap
    echo uac_sa,adb > "$gd/functions"
    echo 239 > "$gd/bDeviceClass"
    echo 0 > "$gd/enable"
    setn 0
    launch
    expect "third start" until_true 8 starts_ge 3
    expect "disabled gadget restored" eq "$(cat "$gd/functions") $(cat "$gd/enable")" "mass_storage,adb 1"
    expect "class reset" eq "$(cat "$gd/bDeviceClass")/$(cat "$gd/bDeviceSubClass")/$(cat "$gd/bDeviceProtocol")" 0/0/0
    reap
    echo uac_sa,adb > "$gd/functions"
    echo 1 > "$gd/enable"
    echo 239 > "$gd/bDeviceClass"
    setn 0
    launch
    expect "fourth start" until_true 8 starts_ge 4
    expect "an enabled audio gadget is restored too" eq "$(cat "$gd/functions") $(cat "$gd/bDeviceClass")" "mass_storage,adb 0"
    finish gadget
}

t_stock_gadget() {
    local gd
    mkroot stock_gadget
    gd=$root/sys/class/android_usb/android0
    setn 3
    echo uac_sa,adb > "$gd/functions"
    echo 239 > "$gd/bDeviceClass"
    echo 2 > "$gd/bDeviceSubClass"
    echo 1 > "$gd/bDeviceProtocol"
    launch
    expect "stock" until_true 8 stocked
    expect "stock never inherits AUDIO" eq "$(cat "$gd/functions") $(cat "$gd/enable")" "mass_storage,adb 1"
    expect "class 0/0/0 for stock" eq "$(cat "$gd/bDeviceClass")/$(cat "$gd/bDeviceSubClass")/$(cat "$gd/bDeviceProtocol")" 0/0/0
    finish stock_gadget
}

t_shutdown_after_crash() {
    local lp
    mkroot shutdown_after_crash
    launch
    expect "started" until_true 8 starts_ge 1
    lp=$(lockpid)
    kill -STOP "$lp"
    kill -9 "$(cat "$root"/ev/pid.*)"
    rm -f "$root"/ev/pid.* "$root/tmp/funeos.launcher.lock/child"
    bb "$root/etc/init.d/S92" stop &
    sleep 0.5
    kill -CONT "$lp"
    wait
    expect "no funeos" eq "$(fakes)" 0
    expect "launcher ended" until_true 6 no_lock
    sleep 2
    expect "no start after shutdown" eq "$(starts)" 1
    finish shutdown_after_crash
}

t_restart_live() {
    mkroot restart_live
    launch
    expect "started" until_true 8 starts_ge 1
    bb "$launcher" restart &
    bb "$launcher" restart &
    wait
    expect "restarted" until_true 10 starts_ge 2
    sleep 4
    expect "one funeos" eq "$(fakes)" 1
    expect "c 0" eq "$(crashes)" 0
    finish restart_live
}

t_dev_binary() {
    mkroot dev_binary
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "dev binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/data/funeos/dev/funeos"
    finish dev_binary
}

t_garbage_runs() {
    mkroot garbage_runs
    echo 08x > "$root/data/funeos/runs"
    echo junk > "$root/tmp/funeos.crashes"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "unparsable n reads 0" eq "$(runs)" 1
    expect "unparsable c reads 0" eq "$(started_with 1 | cut -d' ' -f3)" "args=[]"
    finish garbage_runs
}

t_bt_s40_stock() {
    mkroot bt_s40_stock
    : > "$root/data/funeos/stock"
    bb "$root/etc/init.d/S40" start
    expect "S40 start rc 0" eq $? 0
    expect "stockboot" test -e "$root/tmp/funeos-bt.stockboot"
    expect "bt_init ran" until_true 5 test -e "$root/tmp/bt_init_ok"
    sleep 1
    expect "bt_init once" eq "$(btcount 'bt_init run')" 1
    expect "no funeos-bt init" test ! -e "$root/tmp/funeos-bt.ok"
    rm -f "$root/data/funeos/stock" "$root/tmp/funeos-bt.stockboot" "$root/tmp/bt_init_ok"
    setn 3
    bb "$root/etc/init.d/S40" start
    expect "n 3 stockboot" test -e "$root/tmp/funeos-bt.stockboot"
    expect "n 3 bt_init" until_true 5 test -e "$root/tmp/bt_init_ok"
    finish bt_s40_stock
}

t_bt_s40_funeos() {
    local t0 t1
    mkroot bt_s40_funeos
    setn 2
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S40" start
    expect "S40 start rc 0" eq $? 0
    t1=$(date +%s.%N)
    expect "S40 start returns at once" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 2)}'
    expect "stack up" until_true 10 bt_up
    expect "no stockboot" test ! -e "$root/tmp/funeos-bt.stockboot"
    expect "rfkill 1" eq "$(rfk)" 1
    expect "psload after rfkill 1" eq "$(btcount 'psload rfkill 1')" 1
    expect "bus before hciattach" order "dbus-daemon start" "hciattach start"
    expect "hciattach before bluetoothd" order "hciattach start" "bluetoothd start"
    expect "hciattach -n" btlog_has "hciattach start [0-9]* -n -s 115200 ttyS0 any 3000000"
    expect "bus nofork nopidfile" btlog_has "dbus-daemon start [0-9]* --config-file=$root/etc/funeos-bt/system.conf --nofork --nopidfile"
    expect "main.conf name" grep -qx "Name = Hidizs AP80" "$root/tmp/funeos-bt/main.conf"
    expect "psr name" grep -qx "&0108 = 6948 6964 737a 4120 3850 0030" "$root/tmp/funeos-bt/csr8811.psr"
    expect "psr address" grep -qx "&0001 = 0033 4455 0022 0211" "$root/tmp/funeos-bt/csr8811.psr"
    expect "rootfs psr untouched" cmp -s "$rootfs/etc/csr8811.psr" "$root/etc/csr8811.psr"
    expect "3 daemons" eq "$(bt_fakes)" 3
    fbt_run init
    expect "second init rc 0" eq $? 0
    expect "second init starts nothing" eq "$(btcount 'bluetoothd start')" 1
    finish bt_s40_funeos
}

btlog_has() { btlog | grep -q -- "$1"; }

t_bt_s40_stop() {
    mkroot bt_s40_stop
    fbt_run init
    expect "init rc 0" eq $? 0
    expect "stack up" bt_up
    fbt_run role sink -c aptx
    bb "$root/etc/init.d/S40" stop
    expect "S40 stop rc 0" eq $? 0
    expect "stack down" bt_down
    expect "no daemons" eq "$(bt_fakes)" 0
    expect "bluealsad termed first" order "bluealsad term" "bluetoothd term"
    expect "bluetoothd before hciattach" order "bluetoothd term" "hciattach term"
    expect "hciattach before bus" order "hciattach term" "dbus-daemon term"
    expect "no bt_done" eq "$(btcount 'bt_done run')" 0
    bb "$root/etc/init.d/S40" stop
    expect "without the marker bt_done" eq "$(btcount 'bt_done run')" 1
    finish bt_s40_stop
}

t_bt_s40_stop_handoff() {
    mkroot bt_s40_stop_handoff
    fbt_run init
    echo 3 > "$root/ev/delay.bt_init"
    (bb "$root/usr/libexec/funeos-bt/funeos-bt" handoff &)
    expect "handoff running" until_true 5 test -e "$root/tmp/funeos-bt.handoff"
    expect "bt_init started" until_true 5 btlog_has "bt_init run"
    bb "$root/etc/init.d/S40" stop
    expect "S40 stop waited for bt_init" btlog_has "bt_init done"
    expect "bt_done after the handoff" order "bt_init done" "bt_done run"
    expect "handoff file gone" test ! -e "$root/tmp/funeos-bt.handoff"
    finish bt_s40_stop_handoff
}

t_bt_handoff() {
    mkroot bt_handoff
    fbt_run init
    fbt_run role sink
    fbt_run handoff
    expect "handoff rc 0" eq $? 0
    expect "stack stopped" eq "$(bt_fakes)" 0
    expect "rfkill 0 at bt_init" btlog_has "bt_init run rfkill 0"
    expect "stop before bt_init" order "bluetoothd term" "bt_init run"
    expect "stockboot" test -e "$root/tmp/funeos-bt.stockboot"
    expect "marker gone" test ! -e "$root/tmp/funeos-bt.ok"
    fbt_run handoff
    expect "second handoff runs nothing" eq "$(btcount 'bt_init run')" 1
    fbt_run init
    expect "init refused with stockboot" eq $? 1
    expect "init started nothing" eq "$(bt_fakes)" 0
    rm -f "$root/tmp/funeos-bt.stockboot" "$root/ev/bt.log"
    fbt_run handoff
    expect "no marker: bt_init only" eq "$(btcount 'bt_init run')" 1
    expect "no marker: no term" eq "$(btcount term)" 0
    finish bt_handoff
}

t_bt_safe_then_stock() {
    mkroot bt_safe_then_stock "exit 1"
    fbt_run init
    launch
    expect "stock reached" until_true 30 stocked
    sleep 2
    expect "3 starts" eq "$(starts)" 3
    expect "safe start ran stop" btlog_has "funeos 3 safe stop rc 0"
    expect "stopped at the safe start" order "bluetoothd term" "funeos 3 safe stop"
    expect "bt_init once" eq "$(btcount 'bt_init run')" 1
    expect "no stop at the handoff" eq "$(btcount 'bluetoothd term')" 1
    expect "stockboot" test -e "$root/tmp/funeos-bt.stockboot"
    expect "no BlueZ 5 daemons" eq "$(bt_fakes)" 0
    finish bt_safe_then_stock
}

t_bt_term_handoff() {
    local lp t0 t1
    mkroot bt_term_handoff
    fbt_run init
    echo 6 > "$root/ev/delay.bt_init"
    : > "$root/data/funeos/stock"
    launch
    expect "handoff in bt_init" until_true 10 btlog_has "bt_init run"
    lp=$(lockpid)
    t0=$(date +%s.%N)
    kill -TERM "$lp"
    until_true 3 not_alive "$lp"
    t1=$(date +%s.%N)
    expect "launcher ends within 1 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 1)}'
    expect "handoff finishes" until_true 10 btlog_has "bt_init done"
    finish bt_term_handoff
}

t_bt_handoff_during_init() {
    mkroot bt_handoff_during_init
    echo 3 > "$root/ev/delay.bccmd"
    (bb "$root/usr/libexec/funeos-bt/funeos-bt" init &)
    expect "init in psload" until_true 5 btlog_has "psload"
    fbt_run handoff
    expect "init finished first" order "bluetoothd start" "bluetoothd term"
    expect "then bt_init" order "bluetoothd term" "bt_init run"
    expect "stack stopped" eq "$(bt_fakes)" 0
    finish bt_handoff_during_init
}

t_bt_stale_lock() {
    mkroot bt_stale_lock
    mkdir -p "$root/tmp/funeos-bt.lock"
    bash -c 'exit 0' &
    wait $!
    echo $! > "$root/tmp/funeos-bt.lock/pid"
    fbt_run init
    expect "init rc 0 over a dead holder" eq $? 0
    expect "stack up" bt_up
    expect "lock released" test ! -e "$root/tmp/funeos-bt.lock"
    finish bt_stale_lock
}

t_bt_lock_timeout() {
    local t0 t1 rc
    mkroot bt_lock_timeout
    holder
    t0=$(date +%s)
    fbt_run role sink
    rc=$?
    t1=$(date +%s)
    expect "role exits 1" eq $rc 1
    expect "after about 20 s (got $((t1 - t0)))" awk -v d=$((t1 - t0)) 'BEGIN {exit !(d >= 19 && d <= 26)}'
    expect "holder untouched" alive "$holder_pid"
    t0=$(date +%s)
    fbt_run stop
    rc=$?
    t1=$(date +%s)
    expect "stop rc 0" eq $rc 0
    expect "stop killed the holder after about 20 s (got $((t1 - t0)))" awk -v d=$((t1 - t0)) 'BEGIN {exit !(d >= 19 && d <= 27)}'
    expect "holder dead" until_true 2 not_alive "$holder_pid"
    kill -9 "$holder_pid" 2>/dev/null
    finish bt_lock_timeout
}

t_bt_reused_pid() {
    local s
    mkroot bt_reused_pid
    fbt_run init
    sleep 100 &
    s=$!
    kill -TERM "$(btpid hciattach)"
    echo "$s $root/usr/bin/hciattach -n -s 115200 ttyS0 any 3000000" > "$root/tmp/funeos-bt/hciattach.pid"
    fbt_run stop
    expect "unrelated pid alive" alive "$s"
    expect "rest stopped" eq "$(bt_fakes)" 0
    kill -9 "$s"
    finish bt_reused_pid
}

t_bt_role() {
    local p
    mkroot bt_role
    fbt_run role sink
    expect "role without a stack exits 1" eq $? 1
    fbt_run init
    fbt_run role sink -c aptx -c aptx-hd --initial-volume=50
    expect "role rc 0" eq $? 0
    expect "query" eq "$(fbt_run role --query)" "sink -c aptx -c aptx-hd --initial-volume=50"
    expect "sink args" btlog_has "bluealsad start [0-9]* -p a2dp-sink -c aptx -c aptx-hd --initial-volume=50"
    p=$(btpid bluealsad)
    fbt_run role source -c ldac
    expect "old bluealsad gone" until_true 3 not_alive "$p"
    expect "query source" eq "$(fbt_run role --query)" "source -c ldac"
    expect "one bluealsad" eq "$(pgrep -f "$root/usr/libexec/funeos-bt/bluealsad" | wc -l)" 1
    fbt_run role none
    fbt_run role --query
    expect "query fails with none" eq $? 1
    expect "no bluealsad" eq "$(pgrep -f "$root/usr/libexec/funeos-bt/bluealsad" | wc -l)" 0
    finish bt_role
}

t_bt_init_fail() {
    mkroot bt_init_fail
    echo 1 > "$root/ev/rc.bccmd"
    fbt_run init
    expect "init exits 1" eq $? 1
    expect "stack stopped" bt_down
    expect "no daemons" eq "$(bt_fakes)" 0
    finish bt_init_fail
}

t_bt_restart_stock_marker() {
    mkroot bt_restart_stock_marker
    fbt_run init
    launch
    expect "started" until_true 8 starts_ge 1
    : > "$root/data/funeos/stock"
    bb "$launcher" restart
    expect "stock" until_true 10 stocked
    expect "handoff ran bt_init" until_true 10 btlog_has "bt_init done"
    expect "BlueZ 5 stopped first" order "bluetoothd term" "bt_init run"
    expect "rfkill 0 at bt_init" btlog_has "bt_init run rfkill 0"
    finish bt_restart_stock_marker
}

t_bt_no_stockrule() {
    mkroot bt_no_stockrule
    rm -f "$root/usr/share/funeos/stockrule.sh"
    bb "$root/etc/init.d/S40" start
    expect "S40 start rc 0 without stockrule.sh" eq $? 0
    expect "stock branch" test -e "$root/tmp/funeos-bt.stockboot"
    expect "bt_init ran" until_true 5 test -e "$root/tmp/bt_init_ok"
    expect "no funeos-bt init" test ! -e "$root/tmp/funeos-bt.ok"
    launch
    expect "launcher goes stock" until_true 8 stocked
    expect "no funeos start" eq "$(starts)" 0
    finish bt_no_stockrule
}

t_bt_init_after_handoff() {
    mkroot bt_init_after_handoff
    echo 3 > "$root/ev/delay.bt_init"
    (bb "$root/usr/libexec/funeos-bt/funeos-bt" handoff &)
    expect "handoff holds the lock" until_true 5 btlog_has "bt_init run"
    fbt_run init
    expect "init after the handoff exits 1" eq $? 1
    expect "bt_init done before init returned" btlog_has "bt_init done"
    expect "no BlueZ 5 started" eq "$(btcount 'bluetoothd start')" 0
    expect "no bus started" eq "$(btcount "dbus-daemon start")" 0
    expect "no marker" test ! -e "$root/tmp/funeos-bt.ok"
    finish bt_init_after_handoff
}

group_holder() {
    setsid bash -c 'exec -a funeos-bt-holder bash -c "sleep 200 & echo \$! > '"$root"'/ev/holder.child; wait"' &
    holder_pid=$!
    until_true 3 test -s "$root/ev/holder.child"
    mkdir -p "$root/tmp/funeos-bt.lock"
    echo $holder_pid > "$root/tmp/funeos-bt.lock/pid"
}

t_bt_stop_kills_group() {
    local child t0 t1
    mkroot bt_stop_kills_group
    fbt_run init
    group_holder
    child=$(cat "$root/ev/holder.child")
    expect "holder leads its group" eq "$(awk '{print $5}' "/proc/$holder_pid/stat")" "$holder_pid"
    t0=$(date +%s.%N)
    bb -c "FUNEOS_BT_WAIT=1 exec sh $root/usr/libexec/funeos-bt/funeos-bt stop"
    t1=$(date +%s.%N)
    expect "stop with a 1 s lock wait under 5 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 5)}'
    expect "holder killed" until_true 2 not_alive "$holder_pid"
    expect "holder's child killed with the group" until_true 2 not_alive "$child"
    expect "stack stopped" bt_down
    kill -9 "$child" "$holder_pid" 2>/dev/null
    finish bt_stop_kills_group
}

t_bt_s40_stop_bound() {
    local child t0 t1
    mkroot bt_s40_stop_bound
    fbt_run init
    group_holder
    child=$(cat "$root/ev/holder.child")
    echo "$holder_pid" > "$root/tmp/funeos-bt.handoff"
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S40" stop
    t1=$(date +%s.%N)
    expect "S40 stop with a stuck handoff and lock under 10 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 10)}'
    expect "stack stopped" bt_down
    expect "holder group gone" until_true 2 not_alive "$child"
    kill -9 "$child" "$holder_pid" 2>/dev/null
    finish bt_s40_stop_bound
}

t_bt_name_escapes() {
    mkroot bt_name_escapes
    printf '#!/bin/bash\n[[ $1 == bt_csr_name ]] && echo 5c61 6226\nexit 0\n' > "$root/usr/bin/sa_config"
    fbt_run init
    expect "name with a backslash and an ampersand kept" grep -qxF 'Name = a\&b' "$root/tmp/funeos-bt/main.conf"
    finish bt_name_escapes
}

t_bt_rfkill_off() {
    mkroot bt_rfkill_off
    echo 0 > "$root/sys/class/rfkill/rfkill0/state"
    touch -d @1000 "$root/sys/class/rfkill/rfkill0/state"
    fbt_run stop
    expect "stop rc 0" eq $? 0
    expect "rfkill already 0: not written" eq "$(stat -c %Y "$root/sys/class/rfkill/rfkill0/state")" 1000
    fbt_run init
    expect "init from rfkill 0" bt_up
    expect "rfkill 1 after init" eq "$(rfk)" 1
    expect "psload after rfkill 1" eq "$(btcount 'psload rfkill 1')" 1
    fbt_run stop
    expect "rfkill 0 after stop" eq "$(rfk)" 0
    expect "stack down" bt_down
    finish bt_rfkill_off
}

t_bt_stop_stockboot() {
    mkroot bt_stop_stockboot
    echo 1 > "$root/sys/class/rfkill/rfkill0/state"
    : > "$root/tmp/funeos-bt.stockboot"
    fbt_run stop
    expect "stop rc 0" eq $? 0
    expect "stop under stockboot leaves rfkill" eq "$(rfk)" 1
    finish bt_stop_stockboot
}

t_bt_log_rotate() {
    mkroot bt_log_rotate
    mkdir -p "$root/tmp"
    head -c 300000 /dev/zero > "$root/tmp/funeos-bt.log"
    fbt_run role --query
    expect "big log rotated" test -e "$root/tmp/funeos-bt.log.1"
    expect "fresh log small" awk -v n="$(wc -c < "$root/tmp/funeos-bt.log")" 'BEGIN {exit !(n < 1000)}'
    finish bt_log_rotate
}

tests=$(declare -F | awk '{print $3}' | grep '^t_' | sed 's/^t_//')
[[ $# -gt 0 ]] && tests="$*"
pkill -9 -f "$base/" 2>/dev/null
rm -rf "$base"
mkdir -p "$base/results"
for t in $tests; do
    ("t_$t") > "$base/$t.log" 2>&1 &
done
wait
pass=0
fail=0
for t in $tests; do
    if [[ -f $base/results/$t ]]; then
        cat "$base/results/$t"
        grep -q '^PASS' "$base/results/$t" && pass=$((pass + 1)) || fail=$((fail + 1))
    else
        echo "FAIL $t: no result, see $base/$t.log"
        fail=$((fail + 1))
    fi
done
echo "launcher-test: $pass passed, $fail failed"
((fail == 0))
