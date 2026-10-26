#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
board=${BOARD:-ap80}
rootfs=$(realpath "$work/stock/rootfs")
[[ $board == v1 ]] && rootfs=$(realpath "$work/tempotec-v1/rootfs")
[[ $board == r1 ]] && rootfs=$(realpath "${FUNEOS_R1_UNPACK:-$repo/work/hiby-r1}/rootfs")
fam=ap80
[[ $board == v1 || $board == r1 ]] && fam=x1600
launcher=$repo/overlay/player/usr/bin/funeos.sh
s92=$repo/overlay/player/etc/init.d/S92_03_start_music_player
s40=$repo/overlay/player/etc/init.d/S40bt_init
s35=$repo/overlay/player/etc/init.d/S35_funeos_data
fbt=$repo/overlay/player/usr/libexec/funeos-bt/funeos-bt
s440=$repo/overlay-v1/etc/init.d/adb/S440adb
s11=$repo/overlay-v1/etc/init.d/S11jpeg_display_shell
[[ -x $rootfs/bin/busybox ]] || { echo "launcher-test: no stock rootfs in $rootfs" >&2; exit 1; }
bbdir=$("$repo/build/busybox.sh") || exit 1
pout=${FUNEOS_PLAYER_OUT:-$repo/player/out}
[[ $board == ap80 ]] || pout=$pout/$board
fwsig=${FUNEOS_FWSIG:-$pout/host/funeos-fwsig-test}
[[ -x $fwsig ]] || { echo "launcher-test: no $fwsig, run BOARD=$board player/build.sh host" >&2; exit 1; }

lproc=
sproc=

bb() {
    env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" PATH="$bbdir" ${lproc:+FUNEOS_PROC="$lproc"} \
        FUNEOS_SVC_PROC="${sproc:-$root/svcview}" "$bbdir/busybox" sh "$@"
}

launch_auto() {
    (unshare --map-root-user --map-auto env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" \
        PATH="$bbdir" FUNEOS_SVC_PROC="${sproc:-$root/svcview}" "$bbdir/busybox" sh "$launcher" \
        >> "$root/ev/launcher.out" 2>&1 &)
}

fake_player() {
    cat <<'EOF'
#!/bin/bash
PATH=/usr/bin:/bin
self=$(readlink -f "$0")
r=${self%/usr/bin/funeos}
r=${r%/data/funeos/dev/funeos}
t=${FUNEOS_RUN_DIR:?}
n=$(( $(cat "$r/ev/starts" 2>/dev/null || echo 0) + 1 ))
plan=$(sed -n "${n}p" "$r/plan")
[[ -n $plan ]] || plan=$(tail -n 1 "$r/plan")
up() { cut -d' ' -f1 /proc/uptime; }
trap 'echo "$n term $(up)" >> "$r/ev/events"; : > "$t/funeos.stop"; : > "$r/data/funeos/clean"; rm -f "$r/ev/pid.$$"; exit 0' TERM
echo "$n $self args=[$*] runs=$(cut -d' ' -f1 "$r/data/funeos/runs" 2>/dev/null) c=$(cat "$t/funeos.crashes" 2>/dev/null) at=$(cut -d' ' -f1 /proc/uptime) $plan" >> "$r/ev/starts.log"
echo $$ > "$r/ev/pid.$$"
echo "${FUNEOS_SYS:-}" > "$r/ev/sys.$n"
echo "$FUNEOS_RUN_DIR" > "$r/ev/run.$n"
cat "$r/proc/self/oom_score_adj" > "$r/ev/adj.$n" 2>/dev/null
echo $n > "$r/ev/starts"
if [[ " $* " == *" --safe "* && -e $r/usr/libexec/funeos-bt/funeos-bt ]]; then
    "$FUNEOS_TEST_BUSYBOX" sh "$r/usr/libexec/funeos-bt/funeos-bt" stop
    echo "$(cut -d' ' -f1 /proc/uptime) funeos $n safe stop rc $?" >> "$r/ev/bt.log"
fi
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
        tetrip) echo $(($(cat "$r/data/funeos/tefail" 2>/dev/null || echo 0) + 1)) > "$r/data/funeos/tefail"; : > "$r/data/funeos/tefail.session" ;;
        adj) echo -1000 > "$r/proc/self/oom_score_adj" ;;
        gate) : > "$t/funeos.memgate.exit" ;;
        wait) for ((i = 0; i < $2; i++)); do tick; done; shift ;;
        run) while :; do tick; done ;;
        hang) echo "$n hang $(up)" >> "$r/ev/events"; hb=0; while :; do tick; done ;;
        ignoreterm) trap '' TERM; echo "$n ignoreterm" >> "$r/ev/events" ;;
        segv) rm -f "$r/ev/pid.$$"; kill -SEGV $$ ;;
        exit) rm -f "$r/ev/pid.$$"; exit "$2" ;;
        pwcrash) : > "$t/funeos.poweroff"; rm -f "$r/ev/pid.$$"; kill -SEGV $$ ;;
        recovery) : > "$t/funeos.recovery"; : > "$t/funeos.stop"; rm -f "$r/ev/pid.$$"; exit 0 ;;
        selfrestart) : > "$t/funeos.restart"; rm -f "$r/ev/pid.$$"; exit 0 ;;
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
rf() { cat "$r/sys/class/rfkill/rfkill2/state"; }
delay() { [[ -r $r/ev/delay.$name ]] && sleep "$(cat "$r/ev/delay.$name")"; }
case $name in
    bt_init)
        log "run rfkill $(rf)"
        delay
        echo 1 > "$r/sys/class/rfkill/rfkill2/state"
        : > "$r/tmp/bt_init_ok"
        log done
        exit 0
        ;;
    bt_done)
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
trap 'log "term $$"; [[ $name == hciattach || $name == brcm_patchram_plus ]] && rmdir "$r/sys/class/bluetooth/hci0" 2>/dev/null; exit 0' TERM
delay
case $name in
    dbus-daemon)
        mkdir -p "$r/var/run/dbus"
        (cd "$r/var/run/dbus" && python3 -c 'import socket; socket.socket(socket.AF_UNIX).bind("system_bus_socket")')
        ;;
    hciattach|brcm_patchram_plus)
        mkdir -p "$r/sys/class/bluetooth/hci0"
        ;;
esac
while :; do sleep 1 & wait $!; done
EOF
}

rf_tree() {
    echo wlan > "$root/sys/class/rfkill/rfkill0/type"
    echo 1 > "$root/sys/class/rfkill/rfkill0/state"
    echo bluetooth > "$root/sys/class/rfkill/rfkill2/type"
    echo 0 > "$root/sys/class/rfkill/rfkill2/state"
}

bt_root() {
    local f
    mkdir -p "$root"/usr/libexec/funeos-bt "$root"/usr/share/funeos "$root"/etc/funeos-bt \
        "$root"/sys/class/rfkill/rfkill0 "$root"/sys/class/rfkill/rfkill2 "$root"/sys/class/bluetooth "$root"/var/run \
        "$root"/dev
    cp "$fbt" "$root/usr/libexec/funeos-bt/funeos-bt"
    cp "$repo/overlay/player/etc/funeos-bt/main.conf.in" "$repo/overlay/player/etc/funeos-bt/system.conf" \
        "$root/etc/funeos-bt/"
    cp "$s40" "$root/etc/init.d/S40"
    cp "$rootfs/etc/csr8811.psr" "$root/etc/csr8811.psr"
    rf_tree
    for f in usr/bin/dbus-daemon usr/bin/bccmd usr/bin/hciattach usr/bin/bt_init usr/bin/bt_done \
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
rfk() { cat "$root/sys/class/rfkill/rfkill2/state"; }
wlan_rfk() { cat "$root/sys/class/rfkill/rfkill0/state"; }
btpid() { cut -d' ' -f1 "$root/tmp/funeos/funeos-bt/$1.pid" 2>/dev/null; }
bt_up() { [[ -e $root/tmp/funeos/funeos-bt.ok ]] && alive "$(btpid bluetoothd)"; }
bt_down() {
    local n
    for n in bus hciattach bluetoothd bluealsad; do
        [[ -e $root/tmp/funeos/funeos-bt/$n.pid ]] && return 1
    done
    [[ ! -e $root/tmp/funeos/funeos-bt.ok && $(rfk) == 0 && ! -e $root/var/run/dbus/system_bus_socket ]]
}
bt_fakes() { pgrep -f "$root/usr/(bin/(dbus-daemon|hciattach)|libexec/funeos-bt/(bluetoothd|bluealsad))" | wc -l; }
order() { btlog | awk -v a="$1" -v b="$2" 'index($0, a) && !x {x = NR} index($0, b) {y = NR} END {exit !(x && y && x < y)}'; }
termed() { awk -v a="] term $1 " -v b="] term $2 " 'index($0, a) && !x {x = NR} index($0, b) {y = NR} END {exit !(x && y && x < y)}' "$root/tmp/funeos/funeos-bt.log"; }
holder() {
    bash -c 'exec -a funeos-bt-holder sleep 100' &
    holder_pid=$!
    mkdir -p "$root/tmp/funeos/funeos-bt.lock"
    echo $holder_pid > "$root/tmp/funeos/funeos-bt.lock/pid"
}


fake_blank() {
    cat <<'EOF'
#!/usr/bin/python3
import os, signal, sys, time
r = os.path.realpath(sys.argv[0])[:-len("/data/funeos/dev/funeos")]
ev = r + "/ev/"
if os.path.exists(ev + "blank"):
    os.execv(r + "/usr/bin/funeos", [r + "/usr/bin/funeos"] + sys.argv[1:])
st = open("/proc/self/stat").read().rsplit(")", 1)[1].split()
a, e = int(st[45]), int(st[46])
m = open("/proc/self/mem", "r+b", buffering=0)
m.seek(a)
m.write(b"\0")
m.seek(e - 1)
m.write(b"x")
pid = ev + "pid.%d" % os.getpid()
def term(*_):
    open(ev + "events", "a").write("blank term\n")
    os.remove(pid)
    sys.exit(0)
signal.signal(signal.SIGTERM, term)
open(pid, "w").write("%d\n" % os.getpid())
open(ev + "blank", "w").write("%d\n" % os.getpid())
time.sleep(30)
os.remove(pid)
EOF
}

blank_root() {
    mkdir -p "$root/data/funeos/dev"
    fake_blank > "$root/data/funeos/dev/funeos"
    chmod 755 "$root/data/funeos/dev/funeos"
}

fake_poweroff() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/sbin/poweroff}
cut -d' ' -f1 /proc/uptime >> "$r/ev/poweroff"
echo "$*" >> "$r/ev/poweroff.args"
p=$(cat "$r/tmp/funeos/funeos-wdt.pid" 2>/dev/null)
echo "poweroff petter:$([[ -n $p && $(awk '{print $3}' "/proc/$p/stat" 2>/dev/null) =~ ^[RSD]$ ]] && echo alive || echo dead)" >> "$r/ev/order"
EOF
}

fake_v1() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
name=${r##*/}
r=${r%/usr/bin/$name}
echo "$(cut -d' ' -f1 /proc/uptime) $*" >> "$r/ev/$name"
EOF
}

fake_reboot() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/sbin/reboot}
echo "$(cat "$r/proc/jz/reset/reset" 2>/dev/null)" >> "$r/ev/reboot"
echo "$*" >> "$r/ev/reboot.args"
p=$(cat "$r/tmp/funeos/funeos-wdt.pid" 2>/dev/null)
echo "reboot petter:$([[ -n $p && $(awk '{print $3}' "/proc/$p/stat" 2>/dev/null) =~ ^[RSD]$ ]] && echo alive || echo dead)" >> "$r/ev/order"
EOF
}

fake_args() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
name=${r##*/}
r=${r%/usr/bin/$name}
echo "$*" >> "$r/ev/$name.args"
echo "$name pmsg:$(tail -n 1 "$r/dev/pmsg0" 2>/dev/null | cut -d' ' -f2-)" >> "$r/ev/order"
EOF
}

fake_dmesg() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/bin/dmesg}
echo "dmesg sysrq:$(cat "$r/proc/sysrq-trigger" 2>/dev/null)" >> "$r/ev/order"
echo "fake kernel log"
EOF
}

fake_wdt() {
    cat <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/bin/funeos-wdt}
trap 'echo term >> "$r/ev/wdt"; rm -f "$r/tmp/funeos/funeos-wdt.pid"; exit 0' TERM
echo $$ > "$r/tmp/funeos/funeos-wdt.pid"
while :; do sleep 1 & wait $!; done
EOF
}

fake_kill() {
    cat <<'EOF'
#!/bin/bash
kill "$@"
EOF
}

mkroot() {
    root=$base/$1
    rm -rf "$root"
    mkdir -p "$root"/{tmp,data/funeos,usr/bin,sbin,bin,ev,etc/init.d,proc/jz/reset,proc/self,mnt,svcview}
    mkdir -m 755 "$root/tmp/funeos"
    echo 0 > "$root/proc/self/oom_score_adj"
    local gd=$root/sys/class/android_usb/android0
    mkdir -p "$gd/f_mass_storage/lun" "$root/sys/class/power_supply/usb"
    echo mass_storage,adb > "$gd/functions"
    echo 1 > "$gd/enable"
    echo CONFIGURED > "$gd/state"
    : > "$root/proc/mounts"
    : > "$gd/f_mass_storage/lun/file"
    echo 1 > "$root/sys/class/power_supply/usb/online"
    fake_player > "$root/usr/bin/funeos"
    fake_poweroff > "$root/sbin/poweroff"
    fake_reboot > "$root/sbin/reboot"
    fake_kill > "$root/bin/kill"
    fake_args > "$root/usr/bin/funeos-syncfs"
    fake_dmesg > "$root/bin/dmesg"
    fake_wdt > "$root/usr/bin/funeos-wdt"
    cp "$fwsig" "$root/usr/bin/funeos-fwsig"
    cat > "$root/bin/mount" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/bin/mount}
n=$(( $(wc -l < "$r/ev/mount" 2>/dev/null || echo 0) + 1 ))
echo "$*" >> "$r/ev/mount"
rc=$(sed -n "${n}p" "$r/ev/rc.mount" 2>/dev/null)
[[ $rc == hang ]] && exec sleep 62
[[ ${rc:-0} == 0 && $1 == -o && $2 == ro && -d $r/ev/blockdev ]] && cp -a "$r/ev/blockdev/." "$4"
if [[ $1 == -o && $2 == remount,ro && -s $r/ev/svcpid ]]; then
    p=$(cat "$r/ev/svcpid")
    if kill -0 "$p" 2>/dev/null && [[ $(awk '{print $3}' "/proc/$p/stat" 2>/dev/null) != Z ]]; then
        echo alive > "$r/ev/remount.svc"
    else
        echo dead > "$r/ev/remount.svc"
    fi
fi
exit "${rc:-0}"
EOF
    chmod 755 "$root/bin/mount"
    : > "$root/proc/sysrq-trigger"
    chmod 755 "$root/usr/bin/funeos" "$root/sbin/poweroff" "$root/sbin/reboot" "$root/bin/kill" \
        "$root/usr/bin/funeos-syncfs" "$root/bin/dmesg" "$root/usr/bin/funeos-wdt"
    sed "s|/usr/bin/funeos.sh|sh $launcher|" "$s92" > "$root/etc/init.d/S92"
    printf '%s\n' "${2:-run}" > "$root/plan"
    if [[ $fam == x1600 ]]; then
        v1_root
    else
        bt_root
    fi
    fails=()
}

v1_root() {
    local f
    rm -rf "$root/sys/class/android_usb"
    mkdir -p "$root/etc/funeos" "$root/sys/class/backlight/backlight_pwm0"
    echo "$board" > "$root/etc/funeos/board"
    "$repo/build/vfatopts.sh" "$board" > "$root/etc/funeos/vfat.opts"
    "$repo/build/vfatopts.sh" "$board" group > "$root/etc/funeos/card.opts"
    for f in usr/bin/bootmode.sh usr/bin/adbon usr/bin/funeos-fbmsg; do
        fake_v1 > "$root/$f"
        chmod 755 "$root/$f"
    done
    mkdir -p "$root/bin" "$root/dev"
    cat > "$root/usr/bin/funeos-fatck" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/bin/funeos-fatck}
echo "$*" >> "$r/ev/fatck"
rc=$(cat "$r/ev/rc.fatck" 2>/dev/null)
if [[ $1 == --repair ]]; then
    cut -d' ' -f1 /proc/uptime >> "$r/ev/fatfix.at"
    rc=$(cat "$r/ev/rc.fatfix" 2>/dev/null)
    [[ $rc == hang ]] && exec sleep 120
fi
[[ $rc == hang ]] && exec sleep 62
exit "${rc:-0}"
EOF
    chmod 755 "$root/usr/bin/funeos-fatck"
}

plan() { printf '%s\n' "$@" > "$root/plan"; }
card_dir() { if [[ $fam == x1600 ]]; then echo "$root/usr/data/mnt/sd_0"; else echo "$root/mnt/sd_0"; fi; }
link_name() { if [[ $fam == x1600 ]]; then echo "$board.upt"; else echo update.upt; fi; }
card_image() {
    local dir=$1 name=$2 b=${3:-$board} seq=${4:-1}
    mkdir -p "$dir"
    printf 'image %s %s\n' "$name" "$seq" > "$dir/$name"
    "$repo/build/fwstate.py" sign --key "$base/fwtest.pem" --board "$b" --version "v0.0.$seq" --seq "$seq" \
        --image "$dir/$name" --out "$dir/$name.sig" > /dev/null
}
signed_card() {
    local dir
    dir=$(card_dir)
    card_image "$dir" "$(link_name)"
    echo "/dev/mmcblk0p1 $dir vfat rw 0 0" > "$root/proc/mounts"
}
setn() {
    if [[ $fam == x1600 ]]; then
        echo "$1 $(v1_id)" > "$root/data/funeos/runs"
    else
        echo "$1" > "$root/data/funeos/runs"
    fi
}
setc() { echo "$1" > "$root/tmp/funeos/funeos.crashes"; }
runs() { cut -d' ' -f1 "$root/data/funeos/runs" 2>/dev/null || echo missing; }
crashes() { cat "$root/tmp/funeos/funeos.crashes" 2>/dev/null || echo 0; }
starts() { cat "$root/ev/starts" 2>/dev/null || echo 0; }
lockpid() { cat "$root/tmp/funeos/funeos.launcher.lock/pid" 2>/dev/null; }
in_root() { grep -lzx "FUNEOS_ROOT=$1\(/.*\)\?" /proc/[0-9]*/environ 2>/dev/null | cut -d/ -f3; }
alive() { [[ -n ${1:-} ]] && kill -0 "$1" 2>/dev/null && [[ $(awk '{print $3}' "/proc/$1/stat" 2>/dev/null) != Z ]]; }
fakes() {
    local f n=0
    for f in "$root"/ev/pid.*; do
        [[ -e $f ]] && alive "$(cat "$f")" && n=$((n + 1))
    done
    echo $n
}
rebooted() { [[ -s $root/ev/reboot ]]; }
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
no_lock() { [[ ! -e $root/tmp/funeos/funeos.launcher.lock ]]; }
launchers() { pgrep -f "$launcher\$" | while read -r p; do grep -qz "FUNEOS_ROOT=$root\$" "/proc/$p/environ" 2>/dev/null && echo "$p"; done | wc -l; }
settled() { alive "$(lockpid)" && [[ ! -e $root/tmp/funeos/funeos.launcher.lock/restart && $(fakes) == 1 && $(launchers) == 1 ]]; }
one_or_restarted() { (($(starts) == 1)) || { (($(starts) == 2)) && grep -q "exit [0-9]*, restart" "$root/tmp/funeos/funeos.log"; }; }
ignoring() { grep -qx "$1 ignoreterm" "$root/ev/events" 2>/dev/null; }

expect() {
    local what=$1
    shift
    "$@" || fails+=("$what")
}
eq() { [[ $1 == "$2" ]]; }

reap() {
    local f p
    kill -9 $(in_root "$root") 2>/dev/null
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
    mkdir -m 755 "$root/tmp/funeos"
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

t_row_healthy() {
    mkroot row_healthy "wait 1 healthy run"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "n0 marker" until_true 8 test -e "$root/tmp/funeos/funeos.n0"
    expect "n 0 after healthy" eq "$(runs)" 0
    expect "funeos still runs" eq "$(fakes)" 1
    finish row_healthy
}

t_row_shutdown() {
    local t0 t1 p
    mkroot row_shutdown
    setn 1
    timeout 3 env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" PATH="$bbdir" \
        "$bbdir/busybox" sh "$root/etc/init.d/S92" start
    expect "S92 start exits 0 within 3 s" eq $? 0
    expect "started" until_true 8 starts_ge 1
    expect "n 2 at start" eq "$(runs)" 2
    p=$(cat "$root"/ev/pid.*)
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S92" stop
    t1=$(date +%s.%N)
    expect "funeos gone when S92 stop returns" not_alive "$p"
    expect "n 0 when S92 stop returns" eq "$(runs)" 0
    expect "stop marker" test -e "$root/tmp/funeos/funeos.stop"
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
    expect "ignoring TERM" until_true 8 ignoring 1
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
    : > "$root/tmp/funeos/funeos.poweroff"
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
    expect "FUNEOS_RUN_DIR is the run dir" eq "$(cat "$root/ev/run.1")" "$root/tmp/funeos"
    finish sys_env
}

oom_reset() {
    mkroot "$1"
    plan "adj wait 1 exit 1" "adj run"
    launch
    expect "second start" until_true 10 starts_ge 2
    expect "adj 0 at the first start" eq "$(cat "$root/ev/adj.1")" 0
    expect "adj 0 again after the player set -1000" eq "$(cat "$root/ev/adj.2")" 0
    finish "$1"
}

t_row_oom() { oom_reset row_oom; }

t_v1_oom() { oom_reset v1_oom; }

oom_fail() {
    mkroot "$1"
    chmod 444 "$root/proc/self/oom_score_adj"
    launch
    expect "a failed reset counts a crash" until_true 10 grep -q "exit 125, healthy 0, c 1" "$root/tmp/funeos/funeos.log"
    expect "the player never ran" eq "$(starts)" 0
    finish "$1"
}

t_row_oom_fail() { oom_fail row_oom_fail; }

t_v1_oom_fail() { oom_fail v1_oom_fail; }

gate_exit() {
    mkroot "$1"
    plan "healthy wait 3 gate exit 3" "run"
    setn 1
    launch
    expect "second start" until_true 12 starts_ge 2
    expect "logged as a memory gate exit" grep -q "exit 3, memory gate, c 1" "$root/tmp/funeos/funeos.log"
    expect "n 1 at second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "c 1" eq "$(crashes)" 1
    expect "flag removed" test ! -e "$root/tmp/funeos/funeos.memgate.exit"
    finish "$1"
}

t_row_gate_exit() { gate_exit row_gate_exit; }

t_v1_gate_exit() { gate_exit v1_gate_exit; }

t_v1_gate_three() {
    mkroot v1_gate_three
    plan "healthy wait 3 gate exit 3" "healthy wait 3 gate exit 3" "healthy wait 3 gate exit 3" "run"
    setn 1
    launch
    expect "fourth start" until_true 30 starts_ge 4
    expect "three gate exits" eq "$(grep -c "exit 3, memory gate" "$root/tmp/funeos/funeos.log")" 3
    expect "n 1 at the fourth start" eq "$(started_with 4 | cut -d' ' -f4)" "runs=1"
    expect "no --safe at c 3" eq "$(started_with 4 | cut -d' ' -f3)" "args=[]"
    expect "no crash net" test ! -e "$root/data/funeos/crashnet"
    expect "no reboot" test ! -e "$root/ev/reboot"
    finish v1_gate_three
}

t_row_stop_cmd() {
    mkroot row_stop_cmd
    launch
    expect "started" until_true 8 starts_ge 1
    : > "$root/tmp/funeos/funeos.restart"
    bb "$launcher" stop
    expect "launcher ended" until_true 8 no_lock
    expect "n 0" eq "$(runs)" 0
    expect "restart marker removed" test ! -e "$root/tmp/funeos/funeos.restart"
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

size_restart() {
    mkroot "$1"
    plan "wait 1 selfrestart" "run"
    setn 1
    setc 3
    launch
    expect "second start" until_true 12 starts_ge 2
    expect "exit logged as a restart" grep -q "exit 0, restart" "$root/tmp/funeos/funeos.log"
    expect "not logged as a crash" test -z "$(grep "exit 0, healthy" "$root/tmp/funeos/funeos.log")"
    expect "n 1 at second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "c 0" eq "$(crashes)" 0
    expect "marker cleared" test ! -e "$root/tmp/funeos/funeos.restart"
    expect "one funeos" eq "$(fakes)" 1
    finish "$1"
}

t_row_size_restart() { size_restart row_size_restart; }

t_v1_size_restart() { size_restart v1_size_restart; }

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

t_row_rec_n3() {
    mkroot row_rec_n3
    setn 3
    setc 2
    signed_card
    launch
    expect "reboot" until_true 8 rebooted
    expect "into recovery once" eq "$(cat "$root/ev/reboot")" recovery
    expect "no funeos start" eq "$(starts)" 0
    expect "n 0 before the reboot" eq "$(runs)" 0
    expect "launcher ended" until_true 4 no_lock
    expect "logged" grep -q "n 3, recovery" "$root/tmp/funeos/funeos.log"
    new_boot
    rm -f "$root/ev/reboot"
    setn 7
    launch
    expect "every time, any n from 3" until_true 8 rebooted
    finish row_rec_n3
}

t_row_rec_dev() {
    mkroot row_rec_dev
    setn 3
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "dev binary --safe, n 4" eq "$(started_with 1 | cut -d' ' -f2-4)" "$root/data/funeos/dev/funeos args=[--safe] runs=4"
    expect "no recovery with a dev binary" test ! -e "$root/ev/reboot"
    expect "logged" grep -q "n 3, dev binary, no recovery" "$root/tmp/funeos/funeos.log"
    finish row_rec_dev
}

t_row_rec_nowrite() {
    mkroot row_rec_nowrite
    setn 3
    signed_card
    chmod 555 "$root/data/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "--safe" eq "$(started_with 1 | cut -d' ' -f3)" "args=[--safe]"
    expect "no recovery when n 0 is not written" test ! -e "$root/ev/reboot"
    expect "n still 3" eq "$(runs)" 3
    expect "logged" grep -q "n 3, runs not written, no recovery" "$root/tmp/funeos/funeos.log"
    chmod 755 "$root/data/funeos"
    finish row_rec_nowrite
}

t_row_c8() {
    mkroot row_c8
    setn 0
    setc 8
    launch
    expect "started" until_true 8 starts_ge 1
    expect "c 8: safe start" eq "$(started_with 1 | cut -d' ' -f3,4)" "args=[--safe] runs=1"
    expect "c 8: no recovery" test ! -e "$root/ev/reboot"
    finish row_c8
}

t_row_rm() {
    mkroot row_rm
    setn 5
    signed_card
    launch
    expect "sticky n: recovery" until_true 8 rebooted
    new_boot
    rm -f "$root/data/funeos/runs" "$root/ev/reboot"
    launch
    expect "rm runs: funeos" until_true 8 starts_ge 1
    expect "rm runs: n 1" eq "$(runs)" 1
    finish row_rm
}

t_walk_crash_5s() {
    mkroot walk_crash_5s "wait 1 segv"
    signed_card
    launch
    expect "recovery after the 3rd start" until_true 30 rebooted
    expect "3 funeos starts" eq "$(starts)" 3
    expect "start 1 normal n 1" eq "$(started_with 1 | cut -d' ' -f3,4)" "args=[] runs=1"
    expect "start 2 normal n 2" eq "$(started_with 2 | cut -d' ' -f3,4)" "args=[] runs=2"
    expect "start 3 safe n 3" eq "$(started_with 3 | cut -d' ' -f3,4)" "args=[--safe] runs=3"
    expect "n 0 at the reboot" eq "$(runs)" 0
    expect "one reboot" eq "$(wc -l < "$root/ev/reboot")" 1
    finish walk_crash_5s
}

t_walk_reboot_loop() {
    local b
    mkroot walk_reboot_loop
    signed_card
    for b in 1 2 3; do
        new_boot
        launch
        expect "boot $b start" until_true 8 starts_ge $b
        sleep 1
    done
    new_boot
    launch
    expect "boot 4 recovery" until_true 8 rebooted
    expect "boot 3 safe" eq "$(started_with 3 | cut -d' ' -f3)" "args=[--safe]"
    expect "no 4th start" eq "$(starts)" 3
    new_boot
    rm -f "$root/ev/reboot"
    launch
    expect "the boot after recovery starts funeos, n 1" until_true 8 starts_ge 4
    expect "normal" eq "$(started_with 4 | cut -d' ' -f3,4)" "args=[] runs=1"
    finish walk_reboot_loop
}

t_walk_crash_after_healthy() {
    local i
    mkroot walk_crash_after_healthy "healthy wait 1 segv"
    launch
    expect "10 starts" until_true 60 starts_ge 10
    for i in 1 2 3 4 5; do
        expect "start $i normal n 1" eq "$(started_with $i | cut -d' ' -f3,4)" "args=[] runs=1"
    done
    for i in 6 7 8 9 10; do
        expect "start $i safe n 1" eq "$(started_with $i | cut -d' ' -f3,4)" "args=[--safe] runs=1"
    done
    expect "no recovery for crashes after healthy" test ! -e "$root/ev/reboot"
    finish walk_crash_after_healthy
}

t_stop_during_restart() {
    mkroot stop_during_restart
    plan "ignoreterm wait 4 exit 0" "run"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "ignoring TERM" until_true 8 ignoring 1
    bb "$launcher" restart
    sleep 0.5
    bb "$launcher" stop
    expect "launcher ended after the child" until_true 10 no_lock
    sleep 3
    expect "stop ends the restart" eq "$(starts)" 1
    expect "stopped logged" grep -q "exit 0, stopped" "$root/tmp/funeos/funeos.log"
    expect "no funeos left" eq "$(fakes)" 0
    finish stop_during_restart
}

t_stop_race_exit() {
    local i d n0 n1
    mkroot stop_race_exit
    for i in 1 2 3 4 5; do
        new_boot
        rm -f "$root/ev/starts" "$root/ev/starts.log"
        plan "wait 1 exit 0"
        setn 0
        launch
        until_true 8 starts_ge 1
        d=$(awk -v i=$i 'BEGIN {print 0.6 + i * 0.25}')
        sleep "$d"
        n0=$(starts)
        bb "$launcher" stop
        expect "round $i: launcher ended" until_true 8 no_lock
        n1=$(starts)
        sleep 3
        expect "round $i: no start after the launcher ended" eq "$(starts)" "$n1"
        expect "round $i: at most one start after the stop call ($n0 to $n1)" awk -v a="$n0" -v b="$n1" 'BEGIN {exit !(b <= a + 1)}'
        expect "round $i: no funeos left" eq "$(fakes)" 0
    done
    finish stop_race_exit
}

stop_waits_run() {
    local name=$1 p t0 t1 rc
    mkroot "$name"
    plan "ignoreterm wait 3 exit 0"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "ignoring TERM" until_true 8 ignoring 1
    p=$(cat "$root"/ev/pid.* 2>/dev/null | head -n 1)
    t0=$(uptime_now)
    bb "$launcher" stop
    rc=$?
    t1=$(uptime_now)
    expect "stop rc 0" eq "$rc" 0
    expect "funeos gone when stop returns" not_alive "$p"
    expect "launcher ended when stop returns" no_lock
    expect "stop waited for the exit" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a >= 2)}'
    new_boot
    rm -f "$root/ev/starts" "$root/ev/starts.log" "$root/ev/events"
    setn 0
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    launch
    expect "dev binary started" until_true 8 starts_ge 1
    expect "dev binary runs" eq "$(started_with 1 | cut -d' ' -f2)" "$root/data/funeos/dev/funeos"
    expect "dev binary ignoring TERM" until_true 8 ignoring 1
    p=$(cat "$root"/ev/pid.* 2>/dev/null | head -n 1)
    bb "$launcher" stop
    rc=$?
    expect "dev binary: stop rc 0" eq "$rc" 0
    expect "dev binary gone when stop returns" not_alive "$p"
    expect "dev binary: launcher ended when stop returns" no_lock
    finish "$name"
}

stop_timeout_run() {
    local name=$1 t0 t1 out rc
    mkroot "$name"
    plan "ignoreterm run"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "ignoring TERM" until_true 8 ignoring 1
    t0=$(uptime_now)
    out=$(bb "$launcher" stop 2>&1)
    rc=$?
    t1=$(uptime_now)
    expect "stop rc 1" eq "$rc" 1
    expect "stop says the launcher is still stopping" eq "$out" "funeos.sh: launcher still stopping"
    expect "stop gave up after 15 s" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a >= 14.5 && b - a < 20)}'
    expect "funeos still runs" eq "$(fakes)" 1
    finish "$name"
}

t_stop_waits() { stop_waits_run stop_waits; }
t_stop_timeout() { stop_timeout_run stop_timeout; }
t_v1_stop_waits() { stop_waits_run v1_stop_waits; }
t_v1_stop_timeout() { stop_timeout_run v1_stop_timeout; }

t_exec_window_stop() {
    local p
    mkroot exec_window_stop
    blank_root
    launch
    expect "child with an empty cmdline" until_true 8 test -s "$root/ev/blank"
    p=$(cat "$root/ev/blank")
    expect "cmdline empty" eq "$(tr -d '\0' < "/proc/$p/cmdline")" ""
    bb "$launcher" stop
    expect "launcher ended" until_true 10 no_lock
    expect "child got TERM" grep -qx "blank term" "$root/ev/events"
    expect "child gone" not_alive "$p"
    expect "its exit logged" grep -q "exit 0, stopped" "$root/tmp/funeos/funeos.log"
    expect "no start after the stop" eq "$(starts)" 0
    finish exec_window_stop
}

t_exec_window_restart() {
    local p
    mkroot exec_window_restart
    blank_root
    launch
    expect "child with an empty cmdline" until_true 8 test -s "$root/ev/blank"
    p=$(cat "$root/ev/blank")
    bb "$launcher" restart
    expect "restart rc 0" eq $? 0
    expect "funeos after the restart" until_true 10 starts_ge 1
    expect "child got TERM" grep -qx "blank term" "$root/ev/events"
    expect "child gone" not_alive "$p"
    expect "its exit logged before the restart" grep -q "exit 0, restart" "$root/tmp/funeos/funeos.log"
    expect "one funeos" eq "$(fakes)" 1
    expect "launcher live" alive "$(lockpid)"
    finish exec_window_restart
}

t_stop_then_restart() {
    mkroot stop_then_restart
    launch
    expect "started" until_true 8 starts_ge 1
    bb "$launcher" stop
    bb "$launcher" restart
    expect "restart rc 0" eq $? 0
    expect "a new start after the stop" until_true 10 starts_ge 2
    sleep 3
    expect "one funeos runs" eq "$(fakes)" 1
    expect "launcher live" alive "$(lockpid)"
    finish stop_then_restart
}

t_restart_race() {
    local i
    mkroot restart_race
    plan "wait 1 exit 0" "run"
    launch
    until_true 8 starts_ge 1
    sleep 0.9
    bb "$launcher" restart
    sleep 6
    expect "one funeos runs" eq "$(fakes)" 1
    expect "at most one restart on top of the crash restart" awk -v n="$(starts)" 'BEGIN {exit !(n <= 3)}'
    i=$(starts)
    sleep 3
    expect "the running child is left alone" eq "$(starts)" "$i"
    expect "no term after the restart settled" eq "$(cat "$root/ev/events" 2>/dev/null | grep -c "^$i term")" 0
    finish restart_race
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
    expect "stale dirs removed" eq "$(ls -d "$root"/tmp/funeos/funeos.launcher.lock.stale.* 2>/dev/null | wc -l)" 0
    finish stale_lock
}

t_concurrent_restart() {
    mkroot concurrent_restart
    bb "$launcher" restart &
    bb "$launcher" restart &
    wait
    expect "settled" until_true 20 settled
    expect "one start, or a second one after a logged restart" one_or_restarted
    expect "one funeos" eq "$(fakes)" 1
    expect "launcher live" alive "$(lockpid)"
    expect "one launcher process" eq "$(launchers)" 1
    finish concurrent_restart
}

t_fifo_guard() {
    mkroot fifo_guard
    launch
    expect "started" until_true 8 starts_ge 1
    rm -f "$root/tmp/funeos/funeos.tick"
    : > "$root/tmp/funeos/funeos.tick"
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
    k=$(awk '/no heartbeat/ {print $1; exit}' "$root/tmp/funeos/funeos.log")
    expect "kill 5 polls after last beat (9 to 13 s, got $h to $k)" awk -v a="$h" -v b="$k" 'BEGIN {d = b - a; exit !(d >= 9 && d <= 13)}'
    finish poll_timing
}

t_first_hb_timing() {
    local s k
    mkroot first_hb_timing "nohb run"
    launch
    expect "killed and restarted" until_true 35 starts_ge 2
    s=$(awk '/start/ {print $1; exit}' "$root/tmp/funeos/funeos.log")
    k=$(awk '/no heartbeat/ {print $1; exit}' "$root/tmp/funeos/funeos.log")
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
    (while :; do echo x > "$root/tmp/funeos/funeos.tick"; sleep 0.5; done) &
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
    echo "Linux   File-CD Gadget  0310" > "$gd/f_mass_storage/inquiry_string"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "functions restored" eq "$(cat "$gd/functions")" mass_storage,adb
    expect "strings fune funeAP80" eq "$(cat "$gd/iManufacturer") $(cat "$gd/iProduct")" "fune funeAP80"
    expect "inquiry fune funeAP80, 28 chars" eq "$(cat "$gd/f_mass_storage/inquiry_string")" "fune    funeAP80            "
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

t_shutdown_after_crash() {
    local lp
    mkroot shutdown_after_crash
    launch
    expect "started" until_true 8 starts_ge 1
    lp=$(lockpid)
    kill -STOP "$lp"
    kill -9 "$(cat "$root"/ev/pid.*)"
    rm -f "$root"/ev/pid.* "$root/tmp/funeos/funeos.launcher.lock/child"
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
    echo junk > "$root/tmp/funeos/funeos.crashes"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "unparsable n reads 0" eq "$(runs)" 1
    expect "unparsable c reads 0" eq "$(started_with 1 | cut -d' ' -f3)" "args=[]"
    finish garbage_runs
}

t_bt_s40_funeos() {
    local t0 t1
    mkroot bt_s40_funeos
    setn 3
    : > "$root/data/funeos/stock"
    t0=$(date +%s.%N)
    bb "$root/etc/init.d/S40" start
    expect "S40 start rc 0" eq $? 0
    t1=$(date +%s.%N)
    expect "S40 start returns at once" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 2)}'
    expect "stack up" until_true 10 bt_up
    expect "rfkill 1" eq "$(rfk)" 1
    expect "psload after rfkill 1" eq "$(btcount 'psload rfkill 1')" 1
    expect "bluetoothd logged" until_true 10 btlog_has "bluetoothd start"
    expect "bus before hciattach" order "dbus-daemon start" "hciattach start"
    expect "hciattach before bluetoothd" order "hciattach start" "bluetoothd start"
    expect "hciattach -n" btlog_has "hciattach start [0-9]* -n -s 115200 ttyS0 any 3000000"
    expect "bus nofork nopidfile" btlog_has "dbus-daemon start [0-9]* --config-file=$root/etc/funeos-bt/system.conf --nofork --nopidfile"
    expect "main.conf name" grep -qx "Name = funeAP80" "$root/tmp/funeos/funeos-bt/main.conf"
    expect "psr name" grep -qx "&0108 = 7566 656e 5041 3038" "$root/tmp/funeos/funeos-bt/csr8811.psr"
    expect "psr address" grep -qx "&0001 = 0033 4455 0022 0211" "$root/tmp/funeos/funeos-bt/csr8811.psr"
    expect "rootfs psr untouched" cmp -s "$rootfs/etc/csr8811.psr" "$root/etc/csr8811.psr"
    expect "3 daemons" eq "$(bt_fakes)" 3
    fbt_run init
    expect "second init rc 0" eq $? 0
    expect "second init starts nothing" eq "$(btcount 'bluetoothd start')" 1
    expect "no bt_init at n 3 with a stock file" eq "$(btcount 'bt_init run')" 0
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
    expect "bluealsad termed first" termed bluealsad bluetoothd
    expect "bluetoothd before hciattach" termed bluetoothd hciattach
    expect "hciattach before bus" termed hciattach bus
    bb "$root/etc/init.d/S40" stop
    expect "S40 stop without the marker rc 0" eq $? 0
    expect "no bt_done" eq "$(btcount 'bt_done run')" 0
    expect "no bt_init" eq "$(btcount 'bt_init run')" 0
    finish bt_s40_stop
}

t_bt_stale_lock() {
    mkroot bt_stale_lock
    mkdir -p "$root/tmp/funeos/funeos-bt.lock"
    bash -c 'exit 0' &
    wait $!
    echo $! > "$root/tmp/funeos/funeos-bt.lock/pid"
    fbt_run init
    expect "init rc 0 over a dead holder" eq $? 0
    expect "stack up" bt_up
    expect "lock released" test ! -e "$root/tmp/funeos/funeos-bt.lock"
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
    echo "$s $root/usr/bin/hciattach -n -s 115200 ttyS0 any 3000000" > "$root/tmp/funeos/funeos-bt/hciattach.pid"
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
    expect "sink args" until_true 10 btlog_has "bluealsad start [0-9]* -p a2dp-sink -c aptx -c aptx-hd --initial-volume=50"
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

group_holder() {
    setsid bash -c 'exec -a funeos-bt-holder bash -c "sleep 200 & echo \$! > '"$root"'/ev/holder.child; wait"' &
    holder_pid=$!
    until_true 3 test -s "$root/ev/holder.child"
    mkdir -p "$root/tmp/funeos/funeos-bt.lock"
    echo $holder_pid > "$root/tmp/funeos/funeos-bt.lock/pid"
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

t_bt_rfkill_off() {
    mkroot bt_rfkill_off
    echo 0 > "$root/sys/class/rfkill/rfkill2/state"
    touch -d @1000 "$root/sys/class/rfkill/rfkill2/state"
    fbt_run stop
    expect "stop rc 0" eq $? 0
    expect "rfkill already 0: not written" eq "$(stat -c %Y "$root/sys/class/rfkill/rfkill2/state")" 1000
    fbt_run init
    expect "init from rfkill 0" bt_up
    expect "rfkill 1 after init" eq "$(rfk)" 1
    expect "psload after rfkill 1" eq "$(btcount 'psload rfkill 1')" 1
    fbt_run stop
    expect "rfkill 0 after stop" eq "$(rfk)" 0
    expect "wlan rfkill untouched" eq "$(wlan_rfk)" 1
    expect "stack down" bt_down
    finish bt_rfkill_off
}

t_bt_log_rotate() {
    mkroot bt_log_rotate
    mkdir -p "$root/tmp"
    head -c 300000 /dev/zero > "$root/tmp/funeos/funeos-bt.log"
    fbt_run role --query
    expect "big log rotated" test -e "$root/tmp/funeos/funeos-bt.log.1"
    expect "fresh log small" awk -v n="$(wc -c < "$root/tmp/funeos/funeos-bt.log")" 'BEGIN {exit !(n < 1000)}'
    finish bt_log_rotate
}

v1_lines() { wc -l 2>/dev/null < "$root/ev/$1" || echo 0; }
v1_id() { md5sum < "$root/usr/bin/funeos" | cut -c1-32; }
v1_net() { cat "$root/data/funeos/crashnet" 2>/dev/null; }
v1_at() { started_with "$1" | sed 's/.* at=\([0-9.]*\) .*/\1/'; }

t_v1_adb_first() {
    mkroot v1_adb_first
    launch
    expect "started" until_true 8 starts_ge 1
    expect "adbon once" eq "$(v1_lines adbon)" 1
    expect "adbon done before the funeos start" awk -v a="$(cut -d' ' -f1 "$root/ev/adbon")" -v b="$(v1_at 1)" \
        'BEGIN {exit !(a <= b)}'
    expect "FUNEOS_SYS 1" eq "$(cat "$root/ev/sys.1")" 1
    expect "image binary, no --safe" eq "$(started_with 1 | cut -d' ' -f2,3)" "$root/usr/bin/funeos args=[]"
    new_boot
    mkdir -p "$root/sys/kernel/config/usb_gadget/adb_demo"
    echo 13500000.otg_new > "$root/sys/kernel/config/usb_gadget/adb_demo/UDC"
    launch
    expect "second launch started" until_true 8 starts_ge 2
    expect "no adbon while the adb gadget is bound" eq "$(v1_lines adbon)" 1
    finish v1_adb_first
}

t_v1_crashnet() {
    mkroot v1_crashnet "wait 1 segv"
    signed_card
    launch
    expect "recovery after 3 crashes" until_true 30 rebooted
    expect "3 starts" eq "$(starts)" 3
    expect "start 3 safe n 3" eq "$(started_with 3 | cut -d' ' -f3,4)" "args=[--safe] runs=3"
    expect "bootmode Recovery once" eq "$(cut -d' ' -f2- "$root/ev/bootmode.sh")" Recovery
    expect "one reboot" eq "$(wc -l < "$root/ev/reboot")" 1
    expect "streak recorded" eq "$(v1_net)" "$(v1_id) 3"
    expect "n 0 at the reboot" eq "$(runs)" 0
    expect "no message" test ! -e "$root/ev/funeos-fbmsg"
    expect "remounted read only first" grep -qx "\-o remount,ro $(card_dir)" "$root/ev/mount"
    expect "gate logged" grep -q "crash net: card images checked" "$root/tmp/funeos/funeos.log"
    new_boot
    : > "$root/proc/mounts"
    rm -f "$root/ev/reboot" "$root/ev/mount"
    mkdir -p "$root/sys/class/leds/sgm31324-leds" "$root/sys/class/leds/red" "$root/sys/class/leds/blue"
    echo 9 > "$root/sys/class/leds/sgm31324-leds/led_pattern"
    echo none > "$root/sys/class/leds/red/trigger"
    echo 100 > "$root/sys/class/leds/blue/brightness"
    launch
    expect "3 more starts, launcher ended" until_true 30 no_lock_after 6
    if [[ $board == r1 ]]; then
        expect "R1 red LED back to stock breathing when the launcher stops" eq "$(cat "$root/sys/class/leds/red/trigger")" breathing
        expect "R1 blue LED off when the launcher stops" eq "$(cat "$root/sys/class/leds/blue/brightness")" 0
    else
        expect "status LED off when the launcher stops" eq "$(cat "$root/sys/class/leds/sgm31324-leds/led_pattern")" 0
        expect "R1 LEDs untouched off the R1" eq "$(cat "$root/sys/class/leds/red/trigger") $(cat "$root/sys/class/leds/blue/brightness")" "none 100"
    fi
    expect "6 starts" eq "$(starts)" 6
    expect "mtd5 not written again" eq "$(v1_lines bootmode.sh)" 1
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "message shown" eq "$(v1_lines funeos-fbmsg)" 1
    expect "message font and text" grep -qF "$root/usr/share/funeos/fonts/selawk.ttf funeos does not start. Put the stock $board.upt on the card and flash it with the button recovery." "$root/ev/funeos-fbmsg"
    expect "backlight on" eq "$(cat "$root/sys/class/backlight/backlight_pwm0/brightness" 2>/dev/null)" 35
    expect "logged" grep -q "crashed again after recovery, no funeos" "$root/tmp/funeos/funeos.log"
    expect "record kept" eq "$(v1_net)" "$(v1_id) 3"
    new_boot
    launch
    expect "next boot: message" until_true 8 v1_lines_are funeos-fbmsg 2
    expect "next boot: launcher ended" until_true 8 no_lock
    expect "next boot: message again" eq "$(v1_lines funeos-fbmsg)" 2
    expect "next boot: no funeos start" eq "$(starts)" 6
    expect "next boot: mtd5 not written" eq "$(v1_lines bootmode.sh)" 1
    new_boot
    : > "$root/dev/mmcblk0p1"
    echo 5 > "$root/ev/rc.fatck"
    rm -f "$root/ev/mount" "$root/ev/fatck"
    launch
    expect "crash net: the card mounts" until_true 8 v1_lines_are mount 1
    expect "crash net: launcher ended" until_true 8 no_lock
    expect "crash net: no probe" eq "$(v1_lines fatck)" 0
    expect "crash net: rw with no pend entry" eq "$(grep -c ',ro ' "$root/ev/mount")" 0
    new_boot
    rm -f "$root/ev/mount"
    echo "1234abcd:4000000 5 0 00000000" > "$root/data/funeos/fatfix.pend"
    launch
    expect "crash net pend: the card mounts" until_true 8 v1_lines_are mount 1
    expect "crash net pend: read only" grep -q ',ro ' "$root/ev/mount"
    expect "crash net pend: logged" grep -q "has a repair pending, mounted read only" "$root/tmp/funeos/funeos.log"
    until_true 8 no_lock
    new_boot
    rm -f "$root/ev/mount"
    : > "$root/data/funeos/fatfix.pend"
    chmod 000 "$root/data/funeos/fatfix.pend"
    launch
    expect "crash net unreadable pend: read only" until_true 8 grep -q ',ro ' "$root/ev/mount"
    until_true 8 no_lock
    chmod 644 "$root/data/funeos/fatfix.pend"
    rm -f "$root/data/funeos/fatfix.pend"
    new_boot
    rm -f "$root/ev/mount"
    perl -e '$0 = "/usr/bin/funeos-fatck --repair x"; sleep 3' &
    local live=$!
    echo "$live" > "$root/tmp/funeos/funeos.fatfix"
    launch
    expect "crash net live repair: the card mounts after it" until_true 12 v1_lines_are mount 1
    expect "crash net live repair: waited for it" gone_cmd "$live"
    wait "$live" 2>/dev/null
    until_true 8 no_lock
    new_boot
    rm -f "$root/ev/mount"
    echo 999999 > "$root/tmp/funeos/funeos.fatfix"
    launch
    expect "crash net stale repair marker: the card mounts" until_true 8 v1_lines_are mount 1
    until_true 8 no_lock
    finish v1_crashnet
}

no_lock_after() { (($(starts) >= $1)) && no_lock; }

gate_refused() {
    expect "launcher ended" until_true 40 no_lock_after 3
    expect "3 starts" eq "$(starts)" 3
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "no recovery mark" test ! -e "$root/ev/bootmode.sh"
    expect "no crash net record" test ! -e "$root/data/funeos/crashnet"
    expect "message: $1" grep -qF "funeos does not start. $1 Put the stock $board.upt on the card and flash it with the button recovery." "$root/ev/funeos-fbmsg"
    expect "logged: $2" grep -q "crash net: $2, no recovery" "$root/tmp/funeos/funeos.log"
}

gate_recovered() {
    expect "recovery" until_true 40 rebooted
    expect "bootmode Recovery" eq "$(cut -d' ' -f2- "$root/ev/bootmode.sh")" Recovery
    expect "gate logged" grep -q "crash net: card images checked" "$root/tmp/funeos/funeos.log"
}

t_v1_crashnet_valid() {
    mkroot v1_crashnet_valid "wait 1 segv"
    signed_card
    launch
    gate_recovered
    finish v1_crashnet_valid
}

t_v1_crashnet_none() {
    mkroot v1_crashnet_none "wait 1 segv"
    mkdir -p "$(card_dir)"
    echo "/dev/mmcblk0p1 $(card_dir) vfat rw 0 0" > "$root/proc/mounts"
    launch
    gate_recovered
    finish v1_crashnet_none
}

t_v1_crashnet_unsigned() {
    mkroot v1_crashnet_unsigned "wait 1 segv"
    signed_card
    rm -f "$(card_dir)/$(link_name).sig"
    launch
    gate_refused "$(link_name) on the card is not signed." "$(link_name) not signed, funeos-fwsig 1"
    expect "remounted read only" grep -qx "\-o remount,ro $(card_dir)" "$root/ev/mount"
    finish v1_crashnet_unsigned
}

t_v1_crashnet_board() {
    local other=v1
    [[ $board == v1 ]] && other=r1
    mkroot v1_crashnet_board "wait 1 segv"
    card_image "$(card_dir)" "$(link_name)" "$other"
    echo "/dev/mmcblk0p1 $(card_dir) vfat rw 0 0" > "$root/proc/mounts"
    launch
    gate_refused "$(link_name) on the card is for another board." "$(link_name) for another board"
    finish v1_crashnet_board
}

t_v1_crashnet_older() {
    mkroot v1_crashnet_older "wait 1 segv"
    echo 5 > "$root/etc/funeos/seq"
    card_image "$(card_dir)" "$(link_name)" "$board" 4
    echo "/dev/mmcblk0p1 $(card_dir) vfat rw 0 0" > "$root/proc/mounts"
    launch
    gate_refused "$(link_name) on the card is older." "$(link_name) older, seq under 5"
    finish v1_crashnet_older
}

t_v1_crashnet_seq_equal() {
    mkroot v1_crashnet_seq_equal "wait 1 segv"
    echo 5 > "$root/etc/funeos/seq"
    card_image "$(card_dir)" "$(link_name)" "$board" 5
    echo "/dev/mmcblk0p1 $(card_dir) vfat rw 0 0" > "$root/proc/mounts"
    launch
    gate_recovered
    finish v1_crashnet_seq_equal
}

t_v1_crashnet_two() {
    mkroot v1_crashnet_two "wait 1 segv"
    signed_card
    printf 'other\n' > "$(card_dir)/update.upt"
    launch
    gate_refused "update.upt on the card is not signed." "update.upt not signed, funeos-fwsig 1"
    finish v1_crashnet_two
}

t_v1_crashnet_fifo() {
    mkroot v1_crashnet_fifo "wait 1 segv"
    signed_card
    rm -f "$(card_dir)/$(link_name)"
    mkfifo "$(card_dir)/$(link_name)"
    launch
    gate_refused "$(link_name) on the card is not signed." "$(link_name) not signed, funeos-fwsig 7"
    finish v1_crashnet_fifo
}

t_v1_crashnet_remount_busy() {
    mkroot v1_crashnet_remount_busy "wait 1 segv"
    signed_card
    echo 32 > "$root/ev/rc.mount"
    launch
    gate_refused "The card is busy." "card $(card_dir) not remounted read only"
    expect "one mount call, the remount" eq "$(cat "$root/ev/mount")" "-o remount,ro $(card_dir)"
    finish v1_crashnet_remount_busy
}

unsigned_block() {
    mkdir -p "$root/ev/blockdev"
    printf 'unsigned\n' > "$root/ev/blockdev/$(link_name)"
    : > "$root/dev/mmcblk0p1"
}

t_v1_crashnet_unmounted() {
    mkroot v1_crashnet_unmounted "wait 1 segv"
    unsigned_block
    launch
    gate_refused "$(link_name) on the card is not signed." "$(link_name) not signed, funeos-fwsig 1"
    expect "private read only mount" grep -qx "\-o ro $root/dev/mmcblk0p1 $root/tmp/funeos/funeos.recmnt" "$root/ev/mount"
    finish v1_crashnet_unmounted
}

t_v1_crashnet_dirty() {
    mkroot v1_crashnet_dirty "wait 1 segv"
    unsigned_block
    echo 5 > "$root/ev/rc.fatck"
    launch
    gate_refused "$(link_name) on the card is not signed." "$(link_name) not signed, funeos-fwsig 1"
    expect "left to funeos" grep -q "needs a check, left to funeos" "$root/tmp/funeos/funeos.log"
    expect "no rw mount, the private read only one" eq "$(cat "$root/ev/mount")" "-o ro $root/dev/mmcblk0p1 $root/tmp/funeos/funeos.recmnt"
    finish v1_crashnet_dirty
}

t_v1_crashnet_lun() {
    mkroot v1_crashnet_lun "wait 1 segv"
    unsigned_block
    mkdir -p "$root/sys/kernel/config/usb_gadget/adb_demo/functions/mass_storage.0/lun.0"
    echo /dev/mmcblk0p1 > "$root/sys/kernel/config/usb_gadget/adb_demo/functions/mass_storage.0/lun.0/file"
    launch
    gate_refused "The card is in use by USB." "card exported"
    expect "no mount" test ! -e "$root/ev/mount"
    finish v1_crashnet_lun
}

t_v1_crashnet_mount_fails() {
    mkroot v1_crashnet_mount_fails "wait 1 segv"
    unsigned_block
    printf '0\n32\n' > "$root/ev/rc.mount"
    launch
    gate_refused "The card does not mount." "card $root/dev/mmcblk0p1 not mounted read only"
    finish v1_crashnet_mount_fails
}

t_v1_crashnet_hung() {
    mkroot v1_crashnet_hung "wait 1 segv"
    unsigned_block
    printf '0\nhang\n' > "$root/ev/rc.mount"
    launch
    gate_refused "The card does not mount." "card $root/dev/mmcblk0p1 not mounted read only"
    expect "the mount left running logged" grep -q "mount -o ro .* still running after 10 s" "$root/tmp/funeos/funeos.log"
    finish v1_crashnet_hung
}

t_v1_crashnet_nocard() {
    mkroot v1_crashnet_nocard "wait 1 segv"
    launch
    gate_refused "There is no card." "no card"
    finish v1_crashnet_nocard
}

t_crashnet_ap80() {
    mkroot crashnet_ap80
    setn 3
    mkdir -p "$(card_dir)"
    printf 'unsigned\n' > "$(card_dir)/update.upt"
    echo "/dev/mmcblk0p1 $(card_dir) vfat rw 0 0" > "$root/proc/mounts"
    launch
    expect "logged" until_true 12 grep -q "crash net: update.upt not signed, funeos-fwsig 1, no recovery" \
        "$root/tmp/funeos/funeos.log"
    expect "launcher ended" until_true 12 no_lock
    expect "no funeos start" eq "$(starts)" 0
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "n kept" eq "$(runs)" 3
    expect "remounted read only" grep -qx "\-o remount,ro $(card_dir)" "$root/ev/mount"
    finish crashnet_ap80
}

recovery_names() {
    local want
    want=$(sed -n 's/.*kRecoveryNames\[\] = {"\([^"]*\)", "\([^"]*\)"};/\1 \2/p' "$repo/player/board/$board.h")
    expect "launcher names $board.upt update.upt equal board::kRecoveryNames ($want)" eq "$want" "$board.upt update.upt"
    finish "$1"
}
t_recovery_names() { mkroot recovery_names; recovery_names recovery_names; }
t_v1_recovery_names() { mkroot v1_recovery_names; recovery_names v1_recovery_names; }
hung_mount() {
    local p
    for p in $(in_root "$root"); do
        [[ $(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null) == "sleep 62 " ]] && echo "$p"
    done
}
v1_lines_are() { [[ $(v1_lines "$1") == "$2" ]]; }

t_v1_new_build() {
    local old
    mkroot v1_new_build "wait 1 segv"
    echo "3 0123456789abcdef0123456789abcdef" > "$root/data/funeos/runs"
    echo "0123456789abcdef0123456789abcdef 3" > "$root/data/funeos/crashnet"
    signed_card
    launch
    expect "another build: recovery after its own 3 starts" until_true 30 rebooted
    expect "3 starts" eq "$(starts)" 3
    expect "start 1 n 1, normal" eq "$(started_with 1 | cut -d' ' -f3,4)" "args=[] runs=1"
    expect "bootmode Recovery" eq "$(cut -d' ' -f2- "$root/ev/bootmode.sh")" Recovery
    expect "record of this build" eq "$(v1_net)" "$(v1_id) 3"
    new_boot
    rm -f "$root/ev/reboot"
    setn 3
    old=$(v1_id)
    echo : >> "$root/usr/bin/funeos"
    launch
    expect "a reflashed build with a stale n 3: recovery after its own 3 starts" until_true 30 rebooted
    expect "6 starts" eq "$(starts)" 6
    expect "start 4 n 1, normal" eq "$(started_with 4 | cut -d' ' -f3,4)" "args=[] runs=1"
    expect "two mtd5 writes, one per build" eq "$(v1_lines bootmode.sh)" 2
    expect "record of the new build" eq "$(v1_net)" "$(v1_id) 3"
    expect "the record changed" test "$old" != "$(v1_id)"
    expect "runs names the build" eq "$(cut -d' ' -f2 "$root/data/funeos/runs")" "$(v1_id)"
    finish v1_new_build
}

t_v1_no_board() {
    mkroot v1_no_board
    rm -f "$root/etc/funeos/board"
    setn 3
    signed_card
    launch
    expect "no board file, bootmode.sh present: recovery as v1" until_true 8 rebooted
    expect "bootmode Recovery" eq "$(cut -d' ' -f2- "$root/ev/bootmode.sh")" Recovery
    expect "adbon run" eq "$(v1_lines adbon)" 1
    new_boot
    rm -f "$root/ev/reboot" "$root/data/funeos/crashnet"
    setn 0
    launch
    expect "started" until_true 8 starts_ge 1
    expect "FUNEOS_SYS 1" eq "$(cat "$root/ev/sys.1")" 1
    finish v1_no_board
}

card_case() {
    new_boot
    rm -f "$root/ev/mount" "$root/ev/rc.mount" "$root/ev/starts" "$root/ev/starts.log" "$root/dev/mmcblk0" "$root/dev/mmcblk0p1" \
        "$root/ev/fatck" "$root/ev/rc.fatck" "$root/tmp/funeos/funeos.fatck"
    : > "$root/proc/mounts"
    setn 0
}

v1_bt() {
    local f
    mkdir -p "$root"/usr/libexec/funeos-bt "$root"/etc/funeos-bt "$root"/sys/class/rfkill/rfkill0 \
        "$root"/sys/class/rfkill/rfkill2 "$root"/sys/class/bluetooth "$root"/var/run "$root"/usr/data "$root"/lib/firmware/bt_bcm \
        "$root/sys/devices/platform/md_ingenic,mmc.0/mmc_host/mmc0/mmc0:0001/mmc0:0001:2"
    cp "$fbt" "$root/usr/libexec/funeos-bt/funeos-bt"
    cp "$repo/overlay/player/etc/funeos-bt/main.conf.in" "$repo/overlay/player/etc/funeos-bt/system.conf" \
        "$root/etc/funeos-bt/"
    rf_tree
    for f in usr/bin/dbus-daemon usr/bin/brcm_patchram_plus usr/libexec/funeos-bt/bluetoothd \
        usr/libexec/funeos-bt/bluealsad; do
        fake_bt > "$root/$f"
        chmod 755 "$root/$f"
    done
}

v1_vendor() { echo "$1" > "$root/sys/devices/platform/md_ingenic,mmc.0/mmc_host/mmc0/mmc0:0001/mmc0:0001:2/chipvendor"; }
v1_patch() { btlog | grep "brcm_patchram_plus start" | tail -n 1 | cut -d' ' -f5-; }
v1_patch_args() {
    echo "--enable_hci --baudrate 3000000 --no2bytes --patchram $root/lib/firmware/bt_bcm/$1 $root/dev/ttyS0" \
        "--tosleep=50000 --use_baudrate_for_download --enable_lpm --bd_addr $2"
}

v1_addr_ok() {
    [[ $1 =~ ^4C:BC:98:B0:[0-9A-F]{2}:[0-9A-F]{2}$ ]] || return 1
    local n=$((16#${1:12:2}${1:15:2}))
    ((n >= 10240 && n <= 14336))
}

t_v1_bt() {
    local a
    mkroot v1_bt
    v1_bt
    v1_vendor 0x00
    echo 02:AB:CD:01:23:45 > "$root/usr/data/bt_macaddr.txt"
    fbt_run init
    expect "init rc 0" eq $? 0
    expect "stack up" bt_up
    expect "rfkill 1" eq "$(rfk)" 1
    expect "wlan rfkill untouched" eq "$(wlan_rfk)" 1
    expect "bus before the chip" order "dbus-daemon start" "brcm_patchram_plus start"
    expect "chip before bluetoothd" order "brcm_patchram_plus start" "bluetoothd start"
    expect "vendor 0x00: 1030 hcd, stored address" eq "$(v1_patch)" \
        "$(v1_patch_args BCM4343A1_001.002.009.1010.1030.hcd 02:AB:CD:01:23:45)"
    expect "main.conf name" grep -qx "Name = $([[ $board == r1 ]] && echo funeR1 || echo funeV1)" "$root/tmp/funeos/funeos-bt/main.conf"
    expect "address file kept" eq "$(cat "$root/usr/data/bt_macaddr.txt")" 02:AB:CD:01:23:45
    expect "no psr" test ! -e "$root/tmp/funeos/funeos-bt/csr8811.psr"
    fbt_run role sink -c aptx
    expect "role sink rc 0" eq $? 0
    fbt_run stop
    expect "stop rc 0" eq $? 0
    expect "stack down" bt_down
    expect "no chip process" eq "$(pgrep -f "$root/usr/bin/brcm_patchram_plus" | wc -l)" 0
    expect "chip termed after bluetoothd" termed bluetoothd hciattach
    expect "hci0 gone" test ! -e "$root/sys/class/bluetooth/hci0"
    v1_vendor 0x81
    fbt_run init
    expect "vendor 0x81: 0538 hcd" eq "$(v1_patch)" \
        "$(v1_patch_args BCM4343A1_001.002.009.0122.0538.hcd 02:AB:CD:01:23:45)"
    fbt_run stop
    rm -f "$root/sys/devices/platform/md_ingenic,mmc.0/mmc_host/mmc0/mmc0:0001/mmc0:0001:2/chipvendor"
    rm -f "$root/usr/data/bt_macaddr.txt"
    fbt_run init
    expect "no vendor file: 0538 hcd" eq "$(v1_patch | awk '{print $6}')" \
        "$root/lib/firmware/bt_bcm/BCM4343A1_001.002.009.0122.0538.hcd"
    a=$(cat "$root/usr/data/bt_macaddr.txt" 2>/dev/null)
    expect "address written ($a)" v1_addr_ok "$a"
    expect "written address used" eq "$(v1_patch | awk '{print $NF}')" "$a"
    fbt_run stop
    echo junk > "$root/usr/data/bt_macaddr.txt"
    fbt_run init
    expect "junk address replaced" grep -qx '4C:BC:98:B0:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]' "$root/usr/data/bt_macaddr.txt"
    fbt_run stop
    echo 02:ab:cd:67:89:ef > "$root/usr/data/bt_macaddr.txt"
    fbt_run init
    expect "lowercase address used as is" eq "$(v1_patch | awk '{print $NF}')" 02:ab:cd:67:89:ef
    expect "lowercase address file kept" eq "$(cat "$root/usr/data/bt_macaddr.txt")" 02:ab:cd:67:89:ef
    fbt_run stop
    printf '\r\n 02:AB:CD:01:23:45 \r\n' | tee "$root/usr/data/bt_macaddr.txt" > "$root/ev/addr.crlf"
    fbt_run init
    expect "crlf address trimmed" eq "$(v1_patch | awk '{print $NF}')" 02:AB:CD:01:23:45
    expect "crlf address file kept" cmp -s "$root/ev/addr.crlf" "$root/usr/data/bt_macaddr.txt"
    fbt_run stop
    rm -f "$root/usr/data/bt_macaddr.txt"
    chmod 555 "$root/usr/data"
    fbt_run init
    expect "unwritable data: init rc 0" eq $? 0
    a=$(v1_patch | awk '{print $NF}')
    expect "unwritable data: generated address used ($a)" v1_addr_ok "$a"
    expect "unwritable data: not stored" grep -q "bd address $a not stored" "$root/tmp/funeos/funeos-bt.log"
    expect "unwritable data: no file" test ! -e "$root/usr/data/bt_macaddr.txt" -a ! -e "$root/usr/data/bt_macaddr.txt.new"
    chmod 755 "$root/usr/data"
    fbt_run stop
    expect "no bccmd or hciattach" eq "$(btcount 'psload') $(btcount 'hciattach start')" "0 0"
    finish v1_bt
}

t_v1_card() {
    local t0 sd vf="-t vfat -o $("$repo/build/vfatopts.sh" "$board")"
    mkroot v1_card
    sd=$root/usr/data/mnt/sd_0
    card_case
    : > "$root/dev/mmcblk0"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "p1: started" until_true 8 starts_ge 1
    expect "p1: vfat mount" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0p1 $sd"
    expect "mount point made" test -d "$sd"
    card_case
    : > "$root/dev/mmcblk0p1"
    echo 1 > "$root/ev/rc.mount"
    launch
    expect "vfat fails: started" until_true 8 starts_ge 1
    expect "vfat fails: exfat next, with the card group" eq "$(sed -n 2p "$root/ev/mount")" \
        "-t exfat -o $("$repo/build/vfatopts.sh" "$board" group) $root/dev/mmcblk0p1 $sd"
    card_case
    : > "$root/dev/mmcblk0p1"
    printf '1\n1\n' > "$root/ev/rc.mount"
    launch
    expect "both fail: funeos still starts" until_true 8 starts_ge 1
    expect "both fail: two tries" eq "$(v1_lines mount)" 2
    expect "both fail: logged" grep -q "card $root/dev/mmcblk0p1 not mounted" "$root/tmp/funeos/funeos.log"
    card_case
    : > "$root/dev/mmcblk0"
    launch
    expect "no partition: started" until_true 8 starts_ge 1
    expect "no partition: whole card" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0 $sd"
    card_case
    : > "$root/dev/mmcblk0p1"
    echo "/dev/mmcblk0p1 $sd vfat rw 0 0" > "$root/proc/mounts"
    launch
    expect "mounted: started" until_true 8 starts_ge 1
    expect "mounted: no mount call" test ! -e "$root/ev/mount"
    card_case
    : > "$root/dev/mmcblk0p1"
    echo hang > "$root/ev/rc.mount"
    t0=$(uptime_now)
    launch
    expect "hung vfat: started without the card" until_true 16 starts_ge 1
    expect "hung vfat: no exfat try" eq "$(v1_lines mount)" 1
    expect "hung vfat: start about 10 s later" awk -v a="$(v1_at 1)" -v b="$t0" 'BEGIN {exit !(a - b >= 9.5 && a - b < 14)}'
    expect "hung vfat: logged" grep -q "still running after 10 s, left running" "$root/tmp/funeos/funeos.log"
    expect "hung vfat: mount left running" test -n "$(hung_mount)"
    kill -9 $(hung_mount) 2>/dev/null
    card_case
    launch
    expect "no card: started" until_true 8 starts_ge 1
    expect "no card: no mount call" test ! -e "$root/ev/mount"
    finish v1_card
}

t_v1_card_strays() {
    local sd st vf="-t vfat -o $("$repo/build/vfatopts.sh" "$board")"
    mkroot v1_card_strays
    sd=$root/usr/data/mnt/sd_0
    st=$root/data/funeos/sdmnt-stray
    card_case
    mkdir -p "$sd/.hiby/cache"
    echo db > "$sd/usrlocal_media.db"
    chmod 777 "$sd/.hiby/cache"
    chmod 666 "$sd/usrlocal_media.db"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "stock files: started" until_true 8 starts_ge 1
    expect "stock files: not group or world writable once moved" eq \
        "$(stat -c %a "$st.1/.hiby/cache" "$st.1/usrlocal_media.db" | tr '\n' ' ')" "755 644 "
    expect "stock files: moved" eq "$(cat "$st.1/usrlocal_media.db")" db
    expect "stock files: dirs moved" test -d "$st.1/.hiby/cache"
    expect "stock files: logged" grep -qF "card mount point $sd not empty, moved to $st.1" "$root/tmp/funeos/funeos.log"
    expect "stock files: empty mount point" eq "$(ls -A "$sd")" ""
    expect "stock files: mounted" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0p1 $sd"
    card_case
    echo log > "$sd/battery_log.txt"
    launch
    expect "no card: started" until_true 8 starts_ge 1
    expect "no card: moved to the next free name" eq "$(cat "$st.2/battery_log.txt")" log
    expect "no card: first move kept" eq "$(cat "$st.1/usrlocal_media.db")" db
    expect "no card: no mount point" test ! -e "$sd"
    expect "no card: no mount call" test ! -e "$root/ev/mount"
    card_case
    chmod 666 "$st.1/usrlocal_media.db"
    : > "$root/data/funeos/open"
    chmod 666 "$root/data/funeos/open"
    mkdir -p "$sd"
    echo card > "$sd/song.flac"
    echo "/dev/mmcblk0p1 $sd vfat rw 0 0" > "$root/proc/mounts"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "mounted: started" until_true 8 starts_ge 1
    expect "mounted: nothing moved" test ! -e "$st.3" -a -e "$sd/song.flac"
    expect "mounted: the data dir walk leaves the strays alone" eq \
        "$(stat -c %a "$root/data/funeos/open" "$st.1/usrlocal_media.db" | tr '\n' ' ')" "640 666 "
    rm -f "$root/data/funeos/open"
    card_case
    mkdir -p "$sd/sub"
    echo "/dev/sda1 $sd/sub vfat rw 0 0" > "$root/proc/mounts"
    launch
    expect "mount below: started" until_true 8 starts_ge 1
    expect "mount below: nothing moved" test ! -e "$st.3" -a -e "$sd/song.flac"
    rm -rf "$sd"
    card_case
    mkdir -p "$sd"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "empty: started" until_true 8 starts_ge 1
    expect "empty: nothing moved" test ! -e "$st.3"
    expect "empty: mounted" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0p1 $sd"
    rmdir "$sd"
    card_case
    echo file > "$sd"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "a file: started" until_true 8 starts_ge 1
    expect "a file: moved" eq "$(cat "$st.3")" file
    expect "a file: mounted on a new dir" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0p1 $sd"
    expect "a file: mount point a dir" test -d "$sd"
    card_case
    echo left > "$sd/x"
    chmod 555 "$root/usr/data/mnt"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "move fails: started" until_true 8 starts_ge 1
    chmod 755 "$root/usr/data/mnt"
    expect "move fails: logged" grep -qF "card mount point $sd not empty, not moved" "$root/tmp/funeos/funeos.log"
    expect "move fails: not mounted" test ! -e "$root/ev/mount"
    expect "move fails: guard logged" grep -qF "card mount point $sd not empty, not mounted" "$root/tmp/funeos/funeos.log"
    expect "move fails: files kept" eq "$(cat "$sd/x")" left
    card_case
    : > "$root/dev/mmcblk0p1"
    : > "$root/tmp/funeos/funeos.mkfs"
    launch
    expect "mkfs: started" until_true 8 starts_ge 1
    expect "mkfs: nothing moved" test -e "$sd/x" -a ! -e "$st.4"
    expect "mkfs: no mount call" test ! -e "$root/ev/mount"
    rm -f "$root/tmp/funeos/funeos.mkfs"
    finish v1_card_strays
}

t_v1_card_check() {
    local sd rc t0 vf="-t vfat -o $("$repo/build/vfatopts.sh" "$board")"
    mkroot v1_card_check
    sd=$root/usr/data/mnt/sd_0
    card_case
    : > "$root/dev/mmcblk0p1"
    echo 5 > "$root/ev/rc.fatck"
    launch
    expect "probe 5: started" until_true 8 starts_ge 1
    expect "probe 5: probed p1 with the record and the pend file" eq "$(cat "$root/ev/fatck")" \
        "--probe $root/dev/mmcblk0p1 --record $root/data/funeos/fatcheck.vol --pend $root/data/funeos/fatfix.pend"
    expect "probe 5: left unmounted" test ! -e "$root/ev/mount"
    expect "probe 5: logged" grep -q "card $root/dev/mmcblk0p1 needs a check, left to funeos" "$root/tmp/funeos/funeos.log"
    card_case
    : > "$root/dev/mmcblk0p1"
    echo hang > "$root/ev/rc.fatck"
    t0=$(uptime_now)
    launch
    expect "hung probe: started without the card" until_true 16 starts_ge 1
    expect "hung probe: no mount" test ! -e "$root/ev/mount"
    expect "hung probe: start about 10 s later" awk -v a="$(v1_at 1)" -v b="$t0" 'BEGIN {exit !(a - b >= 9.5 && a - b < 14)}'
    expect "hung probe: logged" grep -q "funeos-fatck --probe $root/dev/mmcblk0p1 --record $root/data/funeos/fatcheck.vol --pend $root/data/funeos/fatfix.pend still running after 10 s, left running" "$root/tmp/funeos/funeos.log"
    expect "hung probe: left running" test -n "$(hung_mount)"
    kill -9 $(hung_mount) 2>/dev/null
    for rc in 0 4; do
        card_case
        : > "$root/dev/mmcblk0p1"
        echo $rc > "$root/ev/rc.fatck"
        launch
        expect "probe $rc: started" until_true 8 starts_ge 1
        expect "probe $rc: mounted as today" eq "$(cat "$root/ev/mount")" "$vf $root/dev/mmcblk0p1 $sd"
    done
    card_case
    : > "$root/dev/mmcblk0p1"
    : > "$root/tmp/funeos/funeos.fatck"
    launch
    expect "check marker: started" until_true 8 starts_ge 1
    expect "check marker: no probe, no mount" eq "$(v1_lines fatck) $(v1_lines mount)" "0 0"
    card_case
    : > "$root/dev/mmcblk0"
    echo 5 > "$root/ev/rc.fatck"
    launch
    expect "no partition: started" until_true 8 starts_ge 1
    expect "no partition: no probe, mounted" eq "$(v1_lines fatck) $(v1_lines mount)" "0 1"
    card_case
    : > "$root/dev/mmcblk0p1"
    mkdir -p "$root/sys/block/mmcblk0"
    echo 1 > "$root/sys/block/mmcblk0/ro"
    echo 5 > "$root/ev/rc.fatck"
    launch
    expect "write protected: started" until_true 8 starts_ge 1
    expect "write protected: no probe, mounted" eq "$(v1_lines fatck) $(v1_lines mount)" "0 1"
    rm -rf "$root/sys/block/mmcblk0"
    card_case
    : > "$root/dev/mmcblk0p1"
    rm -f "$root/usr/bin/funeos-fatck"
    launch
    expect "no checker: started" until_true 8 starts_ge 1
    expect "no checker: mounted" eq "$(v1_lines mount)" 1
    finish v1_card_check
}

fix_case() {
    card_case
    rm -f "$root/ev/fatfix.at" "$root/ev/rc.fatfix" "$root/ev/poweroff" "$root/ev/funeos-fbmsg" "$root/ev/reboot" \
        "$root/sys/class/backlight/backlight_pwm0/brightness" "$root/tmp/funeos/funeos.fatfix" "$root/data/funeos/fatfix.pend" \
        "$root/data/funeos/sd.writer"
    : > "$root/dev/mmcblk0p1"
    echo "/dev/mmcblk0p1 1234abcd:4000000 2048" > "$root/tmp/funeos/funeos.fatfix.want"
}

gone_cmd() { [[ -z $(tr -d '\0' < "/proc/$1/cmdline" 2>/dev/null) ]]; }
repairs() {
    local n
    n=$(grep -c -- '^--repair' "$root/ev/fatck" 2>/dev/null)
    echo "${n:-0}"
}

t_v1_card_fix() {
    local d p
    mkroot v1_card_fix "wait 2 poweroff"
    d=$root/data/funeos
    fix_case
    launch
    expect "P: started" until_true 8 starts_ge 1
    expect "P: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/poweroff"
    expect "P: poweroff once" eq "$(wc -l < "$root/ev/poweroff" 2>/dev/null)" 1
    expect "P: the repair child ran with the claim and the want file's volume and start" eq \
        "$(grep -- '^--repair' "$root/ev/fatck")" \
        "--repair --claim $root/dev/mmcblk0p1 --vol 1234abcd:4000000 --start 2048 --out $d/fatfix.out --log $d/fatfix.log --pend $d/fatfix.pend --side $d"
    expect "P: the repair before the poweroff" awk -v a="$(cat "$root/ev/fatfix.at")" -v b="$(cat "$root/ev/poweroff")" \
        'BEGIN {exit !(a <= b)}'
    expect "P: backlight on" eq "$(cat "$root/sys/class/backlight/backlight_pwm0/brightness" 2>/dev/null)" 35
    expect "P: the keep it in line before the child" grep -qF "$root/usr/share/funeos/fonts/selawk.ttf checking the card, keep it in" "$root/ev/funeos-fbmsg"
    expect "P: the want file removed" test ! -e "$root/tmp/funeos/funeos.fatfix.want"
    expect "P: logged" grep -q "card repair /dev/mmcblk0p1 exit 0" "$root/tmp/funeos/funeos.log"
    expect "P: the writer mark left for the next boot's scan, count 1" eq "$(cat "$d/sd.writer" 2>/dev/null)" 1
    fix_case
    rm -f "$root/tmp/funeos/funeos.fatfix.want"
    launch
    expect "no want: started" until_true 8 starts_ge 1
    expect "no want: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/poweroff"
    expect "no want: no repair, poweroff" eq "$(repairs) $(wc -l < "$root/ev/poweroff" 2>/dev/null)" "0 1"
    expect "no want: no writer mark" test ! -e "$d/sd.writer"
    fix_case
    echo "/dev/mmcblk0p1 /usr/data/mnt/sd_0 vfat rw 0 0" > "$root/proc/mounts"
    launch
    expect "mounted: started" until_true 8 starts_ge 1
    expect "mounted: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/poweroff"
    expect "mounted: no repair, poweroff" eq "$(repairs) $(wc -l < "$root/ev/poweroff" 2>/dev/null)" "0 1"
    expect "mounted: no writer mark" test ! -e "$d/sd.writer"
    fix_case
    echo "/dev/sda1 1234abcd:4000000 2048" > "$root/tmp/funeos/funeos.fatfix.want"
    launch
    expect "not a card partition: started" until_true 8 starts_ge 1
    expect "not a card partition: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/poweroff"
    expect "not a card partition: no repair" eq "$(repairs)" 0
    fix_case
    echo "/dev/mmcblk0p1 1234abcd:4000000" > "$root/tmp/funeos/funeos.fatfix.want"
    launch
    expect "no start: started" until_true 8 starts_ge 1
    expect "no start: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/poweroff"
    expect "no start: no repair" eq "$(repairs)" 0
    fix_case
    plan "wait 2 recovery"
    launch
    expect "recovery: started" until_true 8 starts_ge 1
    expect "recovery: launcher ended" until_true 16 no_lock
    until_true 5 test -s "$root/ev/reboot"
    expect "recovery: no repair, recovery boot" eq "$(repairs) $(v1_lines bootmode.sh) $(v1_lines reboot)" "0 1 1"
    plan "wait 2 poweroff"
    fix_case
    echo hang > "$root/ev/rc.fatfix"
    launch
    expect "hung repair: poweroff after about 90 s" until_true 110 test -s "$root/ev/poweroff"
    expect "hung repair: 90 s bound" awk -v a="$(cat "$root/ev/fatfix.at")" -v b="$(cat "$root/ev/poweroff")" \
        'BEGIN {d = b - a; exit !(d >= 89 && d < 100)}'
    expect "hung repair: logged" grep -q "still running after 90 s, left running" "$root/tmp/funeos/funeos.log"
    for p in $(in_root "$root"); do
        [[ $(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null) == "sleep 120 " ]] && kill -9 "$p"
    done
    card_case
    : > "$root/dev/mmcblk0p1"
    : > "$root/tmp/funeos/funeos.fatfix"
    plan run
    launch
    expect "repair marker: started" until_true 8 starts_ge 1
    expect "repair marker: no probe, no mount" eq "$(v1_lines fatck) $(v1_lines mount)" "0 0"
    rm -f "$root/tmp/funeos/funeos.fatfix"
    finish v1_card_fix
}

t_v1_card_once() {
    local lun
    mkroot v1_card_once
    lun=$root/sys/kernel/config/usb_gadget/adb_demo/functions/mass_storage.0/lun.0
    card_case
    : > "$root/dev/mmcblk0p1"
    plan "wait 1 exit 1" "run"
    launch
    expect "crash: restarted" until_true 12 starts_ge 2
    expect "crash: one mount call, at the first start" eq "$(v1_lines mount)" 1
    card_case
    : > "$root/dev/mmcblk0p1"
    plan run
    mkdir -p "$lun"
    echo /dev/mmcblk0p1 > "$lun/file"
    launch
    expect "lun set: started" until_true 8 starts_ge 1
    expect "lun set: no mount call" test ! -e "$root/ev/mount"
    card_case
    : > "$root/dev/mmcblk0p1"
    echo > "$lun/file"
    launch
    expect "lun newline: started" until_true 8 starts_ge 1
    expect "lun newline: mounted" eq "$(v1_lines mount)" 1
    rm -rf "$root/sys/kernel/config/usb_gadget/adb_demo/functions"
    card_case
    : > "$root/dev/mmcblk0p1"
    : > "$root/tmp/funeos/funeos.mkfs"
    launch
    expect "mkfs: started" until_true 8 starts_ge 1
    expect "mkfs: no mount call" test ! -e "$root/ev/mount"
    card_case
    : > "$root/dev/mmcblk0p1"
    launch
    expect "restart: started" until_true 8 starts_ge 1
    bb "$launcher" restart
    expect "restart: second start" until_true 10 starts_ge 2
    expect "restart: one mount call" eq "$(v1_lines mount)" 1
    card_case
    : > "$root/dev/mmcblk0p1"
    launch
    expect "new launcher: started" until_true 8 starts_ge 1
    bb "$launcher" stop
    expect "new launcher: stopped" until_true 8 no_lock
    bb "$launcher" restart
    expect "new launcher: second start" until_true 10 starts_ge 2
    expect "new launcher: one mount call" eq "$(v1_lines mount)" 1
    finish v1_card_once
}

t_v1_same_build() {
    mkroot v1_same_build
    setn 4
    echo "$(v1_id) 3" > "$root/data/funeos/crashnet"
    launch
    expect "message" until_true 8 v1_lines_are funeos-fbmsg 1
    expect "launcher ended" until_true 8 no_lock
    expect "no funeos start" eq "$(starts)" 0
    expect "no mtd5 write" test ! -e "$root/ev/bootmode.sh"
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "n kept" eq "$(runs)" 4
    bb "$launcher" restart
    expect "restart runs funeos" until_true 8 starts_ge 1
    expect "restart: n 1, normal" eq "$(started_with 1 | cut -d' ' -f3,4)" "args=[] runs=1"
    finish v1_same_build
}

t_v1_healthy_clear() {
    mkroot v1_healthy_clear "wait 1 healthy run"
    setn 1
    echo "$(v1_id) 3" > "$root/data/funeos/crashnet"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "n0 marker" until_true 8 test -e "$root/tmp/funeos/funeos.n0"
    expect "record cleared after healthy" test ! -e "$root/data/funeos/crashnet"
    expect "n 0" eq "$(runs)" 0
    finish v1_healthy_clear
}

t_v1_dev_override() {
    mkroot v1_dev_override
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "dev binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/data/funeos/dev/funeos"
    new_boot
    setn 3
    launch
    expect "n 3 with a dev binary: started" until_true 8 starts_ge 2
    expect "image binary, n 1, normal" eq "$(started_with 2 | cut -d' ' -f2-4)" "$root/usr/bin/funeos args=[] runs=1"
    expect "no mtd5 write" test ! -e "$root/ev/bootmode.sh"
    expect "logged" grep -q "n 3, dev binary off until the next boot" "$root/tmp/funeos/funeos.log"
    finish v1_dev_override
}

launch_ns() {
    (unshare -rm sh -c 'r=$1 b=$2 l=$3; shift 3; mount "$@" &&
        exec env -i HOME=/ FUNEOS_ROOT="$r" FUNEOS_TEST_BUSYBOX="$b/busybox" PATH="$b" "$b/busybox" sh "$l"' \
        sh "$root" "$bbdir" "$launcher" "$@" >> "$root/ev/launcher.out" 2>&1 &)
}

refused() { grep -c "dev binary refused, it or its dirs not owned by uid $1 or group or world writable$2" "$root/tmp/funeos/funeos.log"; }

t_v1_dev_mode() {
    mkroot v1_dev_mode
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    chmod 777 "$root/data/funeos/dev/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "image binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/usr/bin/funeos"
    expect "logged" eq "$(refused "$(id -u)" ", removed")" 1
    expect "removed" test ! -e "$root/data/funeos/dev/funeos"
    finish v1_dev_mode
}

t_v1_dev_owner() {
    mkroot v1_dev_owner
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    launch_ns --bind /usr/bin/true "$root/data/funeos/dev/funeos"
    expect "started" until_true 8 starts_ge 1
    expect "image binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/usr/bin/funeos"
    expect "logged once" eq "$(refused 0 ", not removed")" 1
    finish v1_dev_owner
}

t_v1_dev_dir_owner() {
    mkroot v1_dev_dir_owner
    expect "a root owned /var/empty on the host" eq "$(stat -c %u /var/empty 2> /dev/null)" 0
    mkdir -p "$root/data/funeos/dev" "$root/ev/devlow"
    cp "$root/usr/bin/funeos" "$root/ev/devlow/funeos"
    launch_ns -t overlay overlay -o "lowerdir=/var/empty:$root/ev/devlow" "$root/data/funeos/dev"
    expect "started" until_true 8 starts_ge 1
    expect "image binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/usr/bin/funeos"
    expect "logged once" eq "$(refused 0 ", not removed")" 1
    finish v1_dev_dir_owner
}

t_v1_dev_link() {
    mkroot v1_dev_link
    mkdir -p "$root/ev/realdev"
    cp "$root/usr/bin/funeos" "$root/ev/realdev/funeos"
    ln -s ../../ev/realdev "$root/data/funeos/dev"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "image binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/usr/bin/funeos"
    expect "logged once" eq "$(refused "$(id -u)" ", not removed")" 1
    expect "nothing removed through the link" test -f "$root/ev/realdev/funeos"
    finish v1_dev_link
}

t_v1_dev_owner_root() {
    mkroot v1_dev_owner_root
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    cp "$root/usr/bin/funeos" "$root/ev/dev.own"
    chmod 777 "$root/data/funeos/dev"
    launch_ns --bind "$root/ev/dev.own" "$root/data/funeos/dev/funeos"
    expect "started" until_true 8 starts_ge 1
    expect "dev binary" eq "$(started_with 1 | cut -d' ' -f2)" "$root/data/funeos/dev/funeos"
    expect "not refused" eq "$(refused 0 "")" 0
    expect "dev dir made 750" eq "$(stat -c %a "$root/data/funeos/dev")" 750
    finish v1_dev_owner_root
}

t_v1_dev_streak() {
    local i
    mkroot v1_dev_streak "wait 1 segv"
    mkdir -p "$root/data/funeos/dev"
    cp "$root/usr/bin/funeos" "$root/data/funeos/dev/funeos"
    signed_card
    launch
    expect "recovery after 3 dev and 3 image crashes" until_true 60 rebooted
    expect "6 starts" eq "$(starts)" 6
    for i in 1 2 3; do
        expect "start $i dev" eq "$(started_with $i | cut -d' ' -f2)" "$root/data/funeos/dev/funeos"
    done
    for i in 4 5 6; do
        expect "start $i image" eq "$(started_with $i | cut -d' ' -f2)" "$root/usr/bin/funeos"
    done
    expect "record of the image build" eq "$(v1_net)" "$(v1_id) 3"
    finish v1_dev_streak
}

t_v1_nowrite() {
    mkroot v1_nowrite
    setn 3
    signed_card
    chmod 555 "$root/data/funeos"
    launch
    expect "started" until_true 8 starts_ge 1
    expect "--safe" eq "$(started_with 1 | cut -d' ' -f3)" "args=[--safe]"
    expect "no mtd5 write" test ! -e "$root/ev/bootmode.sh"
    expect "logged" grep -q "n 3, crash net not written, no recovery" "$root/tmp/funeos/funeos.log"
    chmod 755 "$root/data/funeos"
    finish v1_nowrite
}

run_dir_t() {
    local name=$1
    mkroot "$name"
    setn 0
    chmod 777 "$root/tmp/funeos"
    launch
    expect "world writable: started" until_true 8 starts_ge 1
    expect "world writable: made again 755" eq "$(stat -c %a "$root/tmp/funeos")" 755
    expect "world writable: logged" grep -q "run dir $root/tmp/funeos was not a private directory, moved to" \
        "$root/tmp/funeos/funeos.log"
    new_boot
    setn 0
    rmdir "$root/tmp/funeos"
    mkdir -p "$root/elsewhere"
    ln -s ../elsewhere "$root/tmp/funeos"
    launch
    expect "symlink: started" until_true 8 starts_ge 2
    expect "symlink: a real dir in its place" test -d "$root/tmp/funeos" -a ! -L "$root/tmp/funeos"
    expect "symlink: nothing written through it" eq "$(ls -A "$root/elsewhere")" ""
    new_boot
    setn 0
    rmdir "$root/tmp/funeos"
    : > "$root/tmp/funeos"
    launch
    expect "file: started" until_true 8 starts_ge 3
    expect "file: a dir in its place" test -d "$root/tmp/funeos"
    new_boot
    setn 0
    rmdir "$root/tmp/funeos"
    launch
    expect "missing: started" until_true 8 starts_ge 4
    expect "missing: made 755" eq "$(stat -c %a "$root/tmp/funeos")" 755
    finish "$name"
}
t_run_dir() { run_dir_t run_dir; }
t_v1_run_dir() { run_dir_t v1_run_dir; }

t_v1_mtp_strays() {
    local k s1 s2
    mkroot v1_mtp_strays
    k=$root/sys/kernel/config/usb_gadget/adb_demo
    setn 0
    v1_gadget 13500000.otg_new ""
    mkdir -p "$k/functions/ffs.mtp"
    echo "mtp:x:1010:1010:mtp:/:/bin/false" > "$root/etc/passwd"
    sleep 60 < /dev/null > /dev/null 2>&1 &
    s1=$!
    sleep 60 < /dev/null > /dev/null 2>&1 &
    s2=$!
    lproc=$root/view
    mkdir -p "$lproc/$s1" "$lproc/$s2"
    printf 'Name:\tsleep\nUid:\t1010\t1010\t1010\t1010\n' > "$lproc/$s1/status"
    printf 'Name:\tsleep\nUid:\t0\t0\t0\t0\n' > "$lproc/$s2/status"
    launch
    expect "started" until_true 12 starts_ge 1
    expect "a process with the mtp uid is killed" until_true 6 not_alive "$s1"
    expect "a process of another uid is left" alive "$s2"
    expect "logged" grep -q "mtp uid process $s1 killed" "$root/tmp/funeos/funeos.log"
    kill -9 "$s2" 2> /dev/null
    alive "$s1" && kill -9 "$s1"
    lproc=
    finish v1_mtp_strays
}

t_v1_svc_strays() {
    local s1 s2 s3
    mkroot v1_svc_strays
    sleep 60 < /dev/null > /dev/null 2>&1 &
    s1=$!
    sleep 60 < /dev/null > /dev/null 2>&1 &
    s2=$!
    sleep 60 < /dev/null > /dev/null 2>&1 &
    s3=$!
    sproc=$root/svcview
    mkdir -p "$sproc/$s1" "$sproc/$s2" "$sproc/$s3"
    printf 'Name:\tfuneos-svcdemo\nState:\tS (sleeping)\nUid:\t1023\t1023\t1023\t1023\n' > "$sproc/$s1/status"
    printf 'Name:\tsleep\nState:\tS (sleeping)\nUid:\t1031\t1031\t1031\t1031\n' > "$sproc/$s2/status"
    printf 'Name:\tsleep\nState:\tZ (zombie)\nUid:\t1020\t1020\t1020\t1020\n' > "$sproc/$s3/status"
    launch
    expect "started" until_true 12 starts_ge 1
    expect "a process of a helper uid is killed" until_true 6 not_alive "$s1"
    expect "a process of another uid is left" alive "$s2"
    expect "a zombie of a helper uid is skipped" alive "$s3"
    expect "logged" grep -q "svc uid process $s1 killed" "$root/tmp/funeos/funeos.log"
    kill -9 "$s2" "$s3" 2> /dev/null
    alive "$s1" && kill -9 "$s1"
    sproc=
    finish v1_svc_strays
}

t_v1_crashnet_svc() {
    local s1
    mkroot v1_crashnet_svc "wait 1 segv"
    signed_card
    setn 3
    (cd "$(card_dir)" && exec sleep 60) < /dev/null > /dev/null 2>&1 &
    s1=$!
    sproc=$root/svcview
    mkdir -p "$sproc/$s1"
    printf 'Name:\tfuneos-svcdemo\nState:\tS (sleeping)\nUid:\t1024\t1024\t1024\t1024\n' > "$sproc/$s1/status"
    echo "$s1" > "$root/ev/svcpid"
    launch
    gate_recovered
    expect "no funeos start before the gate" eq "$(starts)" 0
    expect "the helper uid process with its cwd on the card is dead at the read only remount" \
        eq "$(cat "$root/ev/remount.svc" 2>/dev/null)" dead
    expect "logged" grep -q "svc uid process $s1 killed" "$root/tmp/funeos/funeos.log"
    alive "$s1" && kill -9 "$s1"
    sproc=
    finish v1_crashnet_svc
}

t_v1_svc_files() {
    mkroot v1_svc_files "wait 2 segv"
    if ! unshare --map-root-user --map-auto true 2> /dev/null; then
        expect "user namespaces with subuids on this host" false
        finish v1_svc_files
        return
    fi
    mkdir -p "$root/dev/shm/d1" "$root/tmp/keep"
    echo a > "$root/tmp/f1"
    echo b > "$root/dev/shm/d1/f2"
    unshare --map-root-user --map-auto chown 1021 "$root/tmp/f1" "$root/dev/shm/d1" "$root/dev/shm/d1/f2"
    launch_auto
    expect "started" until_true 12 starts_ge 1
    expect "a helper uid file and dir removed before the start" test ! -e "$root/tmp/f1" -a ! -e "$root/dev/shm/d1"
    expect "the run dir and other files kept" test -d "$root/tmp/funeos" -a -d "$root/tmp/keep"
    echo c > "$root/tmp/f3"
    unshare --map-root-user --map-auto chown 1026 "$root/tmp/f3"
    expect "restarted after the crash" until_true 12 starts_ge 2
    expect "a helper uid file left during the run removed after the exit" test ! -e "$root/tmp/f3"
    expect "logged" grep -q "svc uid file /tmp/f1 removed" "$root/tmp/funeos/funeos.log"
    finish v1_svc_files
}

t_v1_svc_modes() {
    local p k
    mkroot v1_svc_modes
    k=$root/proc/sys/kernel
    mkdir -p "$root/data/funeos/svc/bin" "$root/data/funeos/cards" "$root/usr/data" "$k"
    chmod 711 "$root/data/funeos/svc"
    chmod 755 "$root/data/funeos/svc/bin" "$root/data/funeos/cards"
    echo x > "$root/data/funeos/svc/uids.bin"
    echo x > "$root/data/funeos/state.json"
    chmod 644 "$root/data/funeos/svc/uids.bin" "$root/data/funeos/state.json"
    for p in wifi_network.txt user.ini; do
        echo x > "$root/usr/data/$p"
        chmod 644 "$root/usr/data/$p"
    done
    for p in kptr_restrict dmesg_restrict; do
        echo 0 > "$k/$p"
    done
    for p in shmmax shmall msgmni msgmnb; do
        echo 4278190079 > "$k/$p"
    done
    echo "32000 1024000000 500 32000" > "$k/sem"
    launch
    expect "started" until_true 12 starts_ge 1
    expect "the data dir 711, its entries closed to others" eq \
        "$(stat -c %a "$root/data/funeos" "$root/data/funeos/state.json" "$root/data/funeos/cards" | tr '\n' ' ')" \
        "711 640 750 "
    expect "the walk leaves svc to funeos" eq \
        "$(stat -c %a "$root/data/funeos/svc" "$root/data/funeos/svc/bin" "$root/data/funeos/svc/uids.bin" |
            tr '\n' ' ')" "711 755 644 "
    expect "the stock Wi-Fi and settings files 600" eq \
        "$(stat -c %a "$root/usr/data/wifi_network.txt" "$root/usr/data/user.ini" | tr '\n' ' ')" "600 600 "
    expect "kernel pointers and dmesg restricted, SysV shm, msg and sem off" eq \
        "$(cat "$k/kptr_restrict" "$k/dmesg_restrict" "$k/shmmax" "$k/shmall" "$k/msgmni" "$k/msgmnb" "$k/sem" |
            tr '\n' ' ')" "1 1 0 0 0 0 0 0 0 0 "
    expect "the log is 600" eq "$(stat -c %a "$root/tmp/funeos/funeos.log")" 600
    finish v1_svc_modes
}

v1_gadget() {
    local k=$root/sys/kernel/config/usb_gadget/adb_demo
    rm -rf "$k" "$root/sys/class/udc"
    mkdir -p "$k/functions/ffs.adb" "$k/functions/uac_sa.a" "$k/configs/c.1" "$k/strings/0x409" \
        "$root/sys/class/udc/13500000.otg_new"
    ln -s "$k/functions/ffs.adb" "$k/configs/c.1/ffs.adb"
    echo fune > "$k/strings/0x409/manufacturer"
    echo "$([[ $board == r1 ]] && echo funeR1 || echo funeV1)" > "$k/strings/0x409/product"
    echo 0x22e1 > "$k/idVendor"
    echo 0xf008 > "$k/idProduct"
    echo 239 > "$k/bDeviceClass"
    echo 2 > "$k/bDeviceSubClass"
    echo 1 > "$k/bDeviceProtocol"
    echo "$1" > "$k/UDC"
    [[ -n $2 ]] && ln -s "$k/functions/uac_sa.a" "$k/configs/c.1/uac_sa.a"
}

v1_desc() {
    local k=$root/sys/kernel/config/usb_gadget/adb_demo f
    for f in UDC idVendor idProduct bDeviceClass bDeviceSubClass bDeviceProtocol strings/0x409/manufacturer \
        strings/0x409/product; do
        printf '%s ' "$(cat "$k/$f")"
    done
    [[ -e $k/configs/c.1/uac_sa.a ]] && printf uac
    [[ -e $k/configs/c.1/ffs.adb ]] && printf adb
}

t_v1_gadget() {
    mkroot v1_gadget
    v1_gadget 13500000.otg_new uac
    launch
    expect "uac left: started" until_true 8 starts_ge 1
    expect "uac left: adb alone, 18d1:d002, class 0, fune strings, bound" eq "$(v1_desc)" "13500000.otg_new 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "uac left: logged" grep -q "gadget restored" "$root/tmp/funeos/funeos.log"
    new_boot
    setn 0
    v1_gadget "" ""
    launch
    expect "unbound: started" until_true 12 starts_ge 2
    expect "unbound: bound to the listed udc" eq "$(v1_desc)" "13500000.otg_new 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "unbound: logged restored" grep -q "gadget restored" "$root/tmp/funeos/funeos.log"
    new_boot
    setn 0
    v1_gadget 13500000.otg_new ""
    launch
    expect "bound, no uac: started" until_true 8 starts_ge 3
    expect "bound, no uac: untouched" eq "$(v1_desc)" "13500000.otg_new 0x22e1 0xf008 239 2 1 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "bound, no uac: nothing logged" test -z "$(grep "gadget [rb]" "$root/tmp/funeos/funeos.log")"
    new_boot
    setn 0
    v1_gadget "" ""
    (sleep 1; echo 13500000.otg_new > "$root/sys/kernel/config/usb_gadget/adb_demo/UDC") &
    launch
    expect "adbd binds 1 s late: started" until_true 12 starts_ge 4
    expect "adbd binds 1 s late: descriptors untouched" eq "$(v1_desc)" "13500000.otg_new 0x22e1 0xf008 239 2 1 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "adbd binds 1 s late: nothing logged" test -z "$(grep "gadget [rb]" "$root/tmp/funeos/funeos.log")"
    new_boot
    setn 0
    v1_gadget "" uac
    chmod 444 "$root/sys/kernel/config/usb_gadget/adb_demo/UDC"
    launch
    expect "bind fails: started" until_true 12 starts_ge 5
    expect "bind fails: uac link removed" eq "$(v1_desc)" " 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "bind fails: logged as failed" grep -q "gadget bind failed" "$root/tmp/funeos/funeos.log"
    expect "bind fails: not logged as restored" test -z "$(grep "gadget restored" "$root/tmp/funeos/funeos.log")"
    chmod 644 "$root/sys/kernel/config/usb_gadget/adb_demo/UDC"
    local k=$root/sys/kernel/config/usb_gadget/adb_demo u1 u2
    new_boot
    setn 0
    v1_gadget "" ""
    rm -f "$k/configs/c.1/ffs.adb"
    mkdir -p "$k/functions/ffs.mtp"
    ln -s "$k/functions/ffs.mtp" "$k/configs/c.1/ffs.mtp"
    ln -s "$k/functions/ffs.adb" "$k/configs/c.1/ffs.adb"
    bash -c "trap '' TERM; exec -a umtprd sleep 60" < /dev/null > /dev/null 2>&1 &
    u1=$!
    mkdir -p "$root/tmp/funeos/funeos-mtp"
    echo "$u1" > "$root/tmp/funeos/funeos-mtp/umtprd.pid"
    launch
    expect "mtp left: started" until_true 12 starts_ge 6
    expect "mtp left: the umtprd that ignores TERM is killed" until_true 6 not_alive "$u1"
    expect "mtp left: ffs.mtp unlinked and removed, pid file gone" test ! -e "$k/configs/c.1/ffs.mtp" -a \
        ! -e "$k/functions/ffs.mtp" -a ! -e "$root/tmp/funeos/funeos-mtp/umtprd.pid"
    expect "mtp left: adb alone, 18d1:d002, fune strings, bound" eq "$(v1_desc)" \
        "13500000.otg_new 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "mtp left: logged" grep -q "umtprd $u1 stopped" "$root/tmp/funeos/funeos.log"
    new_boot
    setn 0
    v1_gadget 13500000.otg_new ""
    mkdir -p "$k/functions/ffs.mtp"
    bash -c "exec -a umtprd sleep 60" < /dev/null > /dev/null 2>&1 &
    u2=$!
    mkdir -p "$root/tmp/funeos/funeos-mtp"
    echo "$u2" > "$root/tmp/funeos/funeos-mtp/umtprd.pid"
    launch
    expect "mtp unlinked: started" until_true 12 starts_ge 7
    expect "mtp unlinked: TERM stops umtprd" until_true 4 not_alive "$u2"
    expect "mtp unlinked: the function dir is removed, adb restored and bound" eq "$(test -e "$k/functions/ffs.mtp" &&
        echo dir)$(v1_desc)" "13500000.otg_new 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    alive "$u1" && kill -9 "$u1"
    alive "$u2" && kill -9 "$u2"
    new_boot
    setn 0
    v1_gadget 13500000.otg_new ""
    mkdir -p "$root/data/funeos/dev" "$root/usr/data"
    chmod 777 "$root/data/funeos" "$root/data/funeos/dev"
    : > "$root/data/funeos/dev/open"
    chmod 666 "$root/data/funeos/dev/open"
    echo "network={}" > "$root/usr/data/wpa_supplicant.conf"
    chmod 644 "$root/usr/data/wpa_supplicant.conf"
    launch
    expect "data modes: started" until_true 12 starts_ge 8
    expect "data modes: the data dir 711, nothing under it group writable or open to others" eq \
        "$(stat -c %a "$root/data/funeos" "$root/data/funeos/dev" "$root/data/funeos/dev/open" | tr '\n' ' ')" \
        "711 750 640 "
    expect "data modes: the stock Wi-Fi config is 600" eq "$(stat -c %a "$root/usr/data/wpa_supplicant.conf")" 600
    new_boot
    setn 0
    v1_gadget 13500000.otg_new ""
    launch
    expect "mtp stop: started" until_true 12 starts_ge 9
    echo > "$k/UDC"
    mkdir -p "$k/functions/ffs.mtp"
    ln -s "$k/functions/ffs.mtp" "$k/configs/c.1/ffs.mtp"
    bb "$launcher" stop
    expect "mtp stop: rc 0" eq $? 0
    expect "mtp stop: launcher ended when stop returns" no_lock
    expect "mtp stop: gadget restored when stop returns" grep -q "gadget restored" "$root/tmp/funeos/funeos.log"
    expect "mtp stop: adb alone, 18d1:d002, fune strings, bound" eq "$(v1_desc)" \
        "13500000.otg_new 0x18d1 0xd002 0 0 0 fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) adb"
    expect "mtp stop: ffs.mtp unlinked and removed" test ! -e "$k/configs/c.1/ffs.mtp" -a ! -e "$k/functions/ffs.mtp"
    finish v1_gadget
}

adb_serial_run() {
    local k=$root/sys/kernel/config
    rm -rf "$k" "$root/dev/usb-ffs" "$root/ev/adbserver.sh"
    mkdir -p "$k"
    env -i HOME=/ FUNEOS_ROOT="$root" PATH="$root/bin:$bbdir" "$bbdir/busybox" sh "$s440" start > /dev/null 2>&1
    until_true 5 test -s "$root/ev/adbserver.sh"
    cat "$k/usb_gadget/adb_demo/strings/0x409/serialnumber" 2>/dev/null
}

t_v1_adb_serial() {
    local f
    mkroot v1_adb_serial
    for f in bin/killall sbin/adbserver.sh; do
        printf '#!/bin/sh\necho "$*" >> %s/ev/%s\n' "$root" "${f##*/}" > "$root/$f"
        chmod 755 "$root/$f"
    done
    printf '#!/bin/sh\necho "$*" >> %s/ev/mount\ng=$4/usb_gadget/adb_demo\n[ "$2" = configfs ] && mkdir -p "$g/strings" "$g/configs" "$g/functions"\nexit 0\n' "$root" > "$root/bin/mount"
    mkdir -p "$root/proc/jz/efuse" "$root/sys/class/net/wlan0"
    echo 02:de:ad:be:ef:01 > "$root/sys/class/net/wlan0/address"
    echo "CHIP_ID: 5a3c0e11d2b44f6c9a8e7b1004000001" > "$root/proc/jz/efuse/efuse_chip_id"
    expect "chip id: the first 4 hex of CHIP_ID, not the MAC" eq "$(adb_serial_run)" "funeos_${board}_5a3c"
    expect "chip id: adbserver.sh 440" eq "$(cat "$root/ev/adbserver.sh")" 440
    expect "chip id: configfs mounted" grep -qx -- "-t configfs none $root/sys/kernel/config" "$root/ev/mount"
    expect "strings fune and the board name" eq "$(cat "$root/sys/kernel/config/usb_gadget/adb_demo/strings/0x409/manufacturer" \
        "$root/sys/kernel/config/usb_gadget/adb_demo/strings/0x409/product" | tr '\n' ' ')" \
        "fune $([[ $board == r1 ]] && echo funeR1 || echo funeV1) "
    echo "CHIP_ID: 5a3" > "$root/proc/jz/efuse/efuse_chip_id"
    expect "short chip id: dev" eq "$(adb_serial_run)" "funeos_${board}_dev"
    rm -rf "$root/proc/jz/efuse"
    expect "no efuse: dev" eq "$(adb_serial_run)" "funeos_${board}_dev"
    rm -f "$root/etc/funeos/board"
    expect "no board file: dev board" eq "$(adb_serial_run)" "funeos_dev_dev"
    mkdir -p "$root/usr/data"
    : > "$root/usr/data/disableadb"
    rm -rf "$root/sys/kernel/config"
    mkdir -p "$root/sys/kernel/config"
    env -i HOME=/ FUNEOS_ROOT="$root" PATH="$root/bin:$bbdir" "$bbdir/busybox" sh "$s440" start > /dev/null 2>&1
    expect "disableadb: no gadget" test ! -e "$root/sys/kernel/config/usb_gadget"
    finish v1_adb_serial
}

t_v1_update() {
    mkroot v1_update "wait 2 recovery"
    setn 1
    launch
    expect "started" until_true 8 starts_ge 1
    expect "launcher ended" until_true 12 no_lock
    expect "reboot" until_true 4 rebooted
    expect "bootmode Recovery" eq "$(cut -d' ' -f2- "$root/ev/bootmode.sh")" Recovery
    expect "n 0" eq "$(runs)" 0
    expect "no record for an update" test ! -e "$root/data/funeos/crashnet"
    finish v1_update
}

fake_wifi() {
    cat <<'EOF'
#!/bin/bash
PATH=/usr/bin:/bin
self=$(readlink -f "$0")
name=${self##*/}
r=${self%/usr/sbin/$name}
r=${r%/sbin/$name}
log() { echo "$(cut -d' ' -f1 /proc/uptime) $name $*" >> "$r/ev/wifi.log"; }
case $name in
    ifconfig|route)
        log "$*"
        [[ $name == ifconfig && -r $r/ev/delay.ifconfig ]] && sleep "$(cat "$r/ev/delay.ifconfig")"
        [[ $name == route && $1 == del ]] && exit 1
        exit 0
        ;;
esac
log "start $$ $*"
case $name in
    wpa_supplicant)
        mkdir -p "$r/run/funeos-wifi/ctrl"
        python3 -c 'import socket, sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' \
            "$r/run/funeos-wifi/ctrl/wlan0"
        trap 'log "term $$"; rm -f "$r/run/funeos-wifi/ctrl/wlan0"; exit 0' TERM
        ;;
    udhcpc)
        pidf= fg=0
        while (($#)); do
            case $1 in
                -p) pidf=$2; shift ;;
                -f) fg=1 ;;
            esac
            shift
        done
        echo $$ > "$pidf"
        trap 'log "term $$"; exit 0' TERM
        if ((fg == 0)); then
            sleep 0.5
            (trap 'exit 0' TERM; echo $BASHPID > "$pidf"; log "forked $BASHPID"; while :; do sleep 1 & wait $!; done) &
            exit 0
        fi
        ;;
esac
while :; do sleep 1 & wait $!; done
EOF
}

wifi_root() {
    local f k
    mkdir -p "$root"/usr/libexec/funeos-wifi "$root"/usr/sbin "$root"/sbin "$root"/run "$root"/etc "$root"/usr/data \
        "$root"/sys/module/cywdhd/parameters
    cp "$repo/overlay-v1/usr/libexec/funeos-wifi/funeos-wifi" "$repo/overlay-v1/usr/libexec/funeos-wifi/udhcpc.script" \
        "$root/usr/libexec/funeos-wifi/"
    for f in usr/sbin/wpa_supplicant sbin/udhcpc sbin/ifconfig sbin/route; do
        fake_wifi > "$root/$f"
        chmod 755 "$root/$f"
    done
    for k in 0:bluetooth:1 1:wlan:0 2:wlan:0; do
        f=$root/sys/class/rfkill/rfkill${k%%:*}
        mkdir -p "$f"
        k=${k#*:}
        echo "${k%:*}" > "$f/type"
        echo "${k#*:}" > "$f/state"
    done
    : > "$root/sys/module/cywdhd/parameters/bcm_mac_address"
    echo 42:fd:f3:00:00:01 > "$root/usr/data/macaddr.txt"
    printf 'nameserver 9.9.9.9 # eth0\nnameserver 10.0.0.1 # wlan0\n' > "$root/etc/resolv.conf"
}

wifi_run() { bb "$root/usr/libexec/funeos-wifi/funeos-wifi" "$@"; }
wpid() { cut -d' ' -f1 "$root/run/funeos-wifi/$1.pid" 2>/dev/null; }
wifi_fakes() { pgrep -f "$root/(usr/sbin/wpa_supplicant|sbin/udhcpc)" | wc -l; }
rfstates() { cat "$root"/sys/class/rfkill/rfkill{0,1,2}/state | tr -d '\n'; }
wifi_down() { [[ $(wifi_fakes) == 0 && ! -e $root/run/funeos-wifi/wpa_supplicant.pid && $(rfstates) == 100 ]]; }
within() { awk -v a="$1" -v b="$2" -v m="$3" 'BEGIN {exit !(b - a < m)}'; }
script_env() { env -i HOME=/ FUNEOS_ROOT="$root" PATH="$bbdir" "$@"; }

t_v1_wifi_helper() {
    local t0 t1 out w u u2 m c
    mkroot v1_wifi_helper
    wifi_root
    v1_gadget 13500000.otg_new ""
    m=$root/ev/gadget.mark
    touch "$m"
    sleep 0.1
    t0=$(uptime_now)
    out=$(wifi_run up | cat)
    t1=$(uptime_now)
    expect "up done" eq "$out" "up done"
    expect "up returns with stdout a pipe while udhcpc holds its own" within "$t0" "$t1" 3
    w=$(wpid wpa_supplicant)
    u=$(wpid udhcpc)
    expect "wpa_supplicant alive" alive "$w"
    expect "udhcpc alive" alive "$u"
    expect "udhcpc pid is the one started" grep -q "start udhcpc $u\$" "$root/tmp/funeos/funeos-wifi.log"
    expect "udhcpc runs with -f and the script" grep -qF "udhcpc start $u -f -i wlan0 -p $root/run/funeos-wifi/udhcpc.pid -s $root/usr/libexec/funeos-wifi/udhcpc.script -x hostname:$([[ $board == r1 ]] && echo funeR1 || echo funeV1)" "$root/ev/wifi.log"
    expect "only wlan switches unblocked, bluetooth kept" eq "$(rfstates)" 111
    expect "mac filled from macaddr.txt" eq "$(cat "$root/sys/module/cywdhd/parameters/bcm_mac_address")" 42:fd:f3:00:00:01
    expect "config seeded 600 in a 700 dir" eq "$(stat -c %a "$root/data/funeos/wifi/wpa_supplicant.conf" "$root/data/funeos/wifi" | tr '\n' ' ')" "600 700 "
    expect "config seed" eq "$(head -n 1 "$root/data/funeos/wifi/wpa_supplicant.conf")" "ctrl_interface=$root/run/funeos-wifi/ctrl"
    sleep 1
    expect "udhcpc keeps its pid with -f" eq "$(wpid udhcpc)" "$u"
    expect "second up: up done" eq "$(wifi_run up)" "up done"
    expect "second up starts nothing" eq "$(wpid wpa_supplicant) $(wpid udhcpc) $(wifi_fakes)" "$w $u 2"
    expect "dhcp done" eq "$(wifi_run dhcp)" "dhcp done"
    u2=$(wpid udhcpc)
    expect "dhcp: a new udhcpc pid" test -n "$u2" -a "$u2" != "$u"
    expect "dhcp: the old one gone, one udhcpc alive" eq "$(alive "$u" && echo old) $(pgrep -f "$root/sbin/udhcpc" | wc -l)" " 1"
    expect "down done" eq "$(wifi_run down)" "down done"
    expect "down: daemons gone, wlan blocked, bluetooth kept" wifi_down
    expect "down: no socket, no pid files" test ! -e "$root/run/funeos-wifi/ctrl/wlan0" -a ! -e "$root/run/funeos-wifi/udhcpc.pid"
    expect "down: the wlan0 resolver line removed, others kept" eq "$(cat "$root/etc/resolv.conf")" "nameserver 9.9.9.9 # eth0"
    expect "down: wlan0 down" grep -q "ifconfig wlan0 0.0.0.0 down" "$root/ev/wifi.log"
    echo "999999 wpa_supplicant" > "$root/run/funeos-wifi/wpa_supplicant.pid"
    echo 999998 > "$root/run/funeos-wifi/udhcpc.pid"
    expect "down with dead pids" eq "$(wifi_run down)" "down done"
    expect "down with dead pids: pid files removed" test ! -e "$root/run/funeos-wifi/wpa_supplicant.pid" -a ! -e "$root/run/funeos-wifi/udhcpc.pid"
    expect "the gadget untouched" test -z "$(find "$root/sys/kernel" -newer "$m")"
    c=$root/data/funeos/wifi/wpa_supplicant.conf
    printf 'ctrl_interface=/run/flatdap-wifi/ctrl\nupdate_config=1\nbss_max_count=64\n\nnetwork={\n\tssid="Test Home"\n\tpsk="not a real key"\n\tctrl_interface=/run/flatdap-wifi/ctrl\n}\n\nnetwork={\n\tssid="ctrl_interface=/run/flatdap-wifi/ctrl"\n\tkey_mgmt=NONE\n}\n' > "$c"
    { echo "ctrl_interface=$root/run/funeos-wifi/ctrl"; tail -n +2 "$c"; } > "$root/ev/conf.want"
    echo stale > "$c.seed.tmp"
    expect "old ctrl conf: up done" eq "$(wifi_run up)" "up done"
    expect "old ctrl conf: ctrl_interface follows the run dir, networks and indented lines kept" cmp -s "$c" "$root/ev/conf.want"
    expect "old ctrl conf: still 600" eq "$(stat -c %a "$c")" 600
    expect "old ctrl conf: stale temp file removed, none left" eq "$(ls "$root/data/funeos/wifi")" wpa_supplicant.conf
    expect "old ctrl conf: rewrite logged" grep -q "conf: ctrl_interface $root/run/funeos-wifi/ctrl\$" "$root/tmp/funeos/funeos-wifi.log"
    cp "$c" "$root/ev/conf.kept"
    wifi_run down > /dev/null
    expect "current ctrl conf: up done" eq "$(wifi_run up)" "up done"
    expect "current ctrl conf: unchanged" cmp -s "$c" "$root/ev/conf.kept"
    wifi_run down > /dev/null
    printf 'ctrl_interface=%s\nupdate_config=1\nctrl_interface=/run/flatdap-wifi/ctrl\n\nnetwork={\n\tssid="Test Home"\n\tkey_mgmt=NONE\n}\n' "$root/run/funeos-wifi/ctrl" > "$c"
    sed "s|^ctrl_interface=.*|ctrl_interface=$root/run/funeos-wifi/ctrl|" "$c" > "$root/ev/conf.want"
    expect "two ctrl lines, the last old: up done" eq "$(wifi_run up)" "up done"
    expect "two ctrl lines, the last old: both follow the run dir" cmp -s "$c" "$root/ev/conf.want"
    wifi_run down > /dev/null
    printf 'update_config=1\n\nnetwork={\n\tssid="Test Home"\n\tkey_mgmt=NONE\n}\n' > "$c"
    cp "$c" "$root/ev/conf.kept"
    wifi_run up > /dev/null
    expect "no ctrl line: conf left as it is" cmp -s "$c" "$root/ev/conf.kept"
    wifi_run down > /dev/null
    sed 's/udhcpc" -f -i/udhcpc" -i/' "$root/usr/libexec/funeos-wifi/funeos-wifi" > "$root/usr/libexec/funeos-wifi/nof"
    bb "$root/usr/libexec/funeos-wifi/nof" up > /dev/null
    u=$(grep "start udhcpc" "$root/tmp/funeos/funeos-wifi.log" | tail -n 1 | awk '{print $NF}')
    sleep 1.5
    expect "control: without -f the fake forks and rewrites its pid file" test "$(wpid udhcpc)" != "$u"
    wifi_run down > /dev/null
    finish v1_wifi_helper
}

t_v1_wifi_slow() {
    mkroot v1_wifi_slow
    wifi_root
    echo 4 > "$root/ev/delay.ifconfig"
    (setsid env -i HOME=/ FUNEOS_ROOT="$root" PATH="$bbdir" "$bbdir/busybox" sh "$root/usr/libexec/funeos-wifi/funeos-wifi" \
        up > /dev/null 2>&1 &)
    expect "up holds the lock" until_true 4 test -e "$root/run/funeos-wifi/lock/pid"
    expect "down done" eq "$(wifi_run down)" "down done"
    sleep 5
    expect "after down no daemon starts" wifi_down
    expect "the up group was killed" grep -q "lock holder group" "$root/tmp/funeos/funeos-wifi.log"
    finish v1_wifi_slow
}

t_v1_wifi_script() {
    local s
    mkroot v1_wifi_script
    wifi_root
    s=$root/usr/libexec/funeos-wifi/udhcpc.script
    mkdir -p "$root/run/funeos-wifi"
    printf 'ssid 4142\nid 3\n' > "$root/run/funeos-wifi/net"
    rm -f "$root/etc/resolv.conf"
    script_env interface=wlan0 ip=10.0.0.9 subnet=255.255.255.0 router=10.0.0.1 dns="10.0.0.1 10.0.0.2" \
        "$bbdir/busybox" sh "$s" bound > /dev/null
    expect "bound: lease with the identity" eq "$(tr '\n' ';' < "$root/run/funeos-wifi/lease")" \
        "ip 10.0.0.9;router 10.0.0.1;dns 10.0.0.1 10.0.0.2;ssid 4142;id 3;"
    expect "bound: resolver lines" eq "$(grep -c '# wlan0$' "$root/etc/resolv.conf")" 2
    expect "bound: resolv.conf 644" eq "$(stat -c %a "$root/etc/resolv.conf")" 644
    expect "bound: address" grep -q "ifconfig wlan0 10.0.0.9 netmask 255.255.255.0" "$root/ev/wifi.log"
    expect "bound: route" grep -q "route add default gw 10.0.0.1 dev wlan0" "$root/ev/wifi.log"
    echo 'nameserver 9.9.9.9 # eth0' >> "$root/etc/resolv.conf"
    script_env interface=wlan0 ip=10.0.0.10 router=10.0.0.1 dns=10.0.0.1 "$bbdir/busybox" sh "$s" renew > /dev/null
    expect "renew: lease updated" eq "$(head -n 1 "$root/run/funeos-wifi/lease")" "ip 10.0.0.10"
    expect "renew: one wlan0 line, others kept" eq "$(grep -c '# wlan0$' "$root/etc/resolv.conf") $(grep -c '# eth0$' "$root/etc/resolv.conf")" "1 1"
    script_env interface=wlan0 "$bbdir/busybox" sh "$s" deconfig > /dev/null
    expect "deconfig: lease gone" test ! -e "$root/run/funeos-wifi/lease"
    expect "deconfig: no wlan0 line" eq "$(cat "$root/etc/resolv.conf")" "nameserver 9.9.9.9 # eth0"
    expect "deconfig: address cleared" grep -q "ifconfig wlan0 0.0.0.0" "$root/ev/wifi.log"
    finish v1_wifi_script
}

t_v1_wifi_quit() {
    mkroot v1_wifi_quit
    wifi_root
    wifi_run up > /dev/null
    launch
    expect "started" until_true 8 starts_ge 1
    bb "$launcher" stop
    expect "launcher ended" until_true 8 no_lock
    expect "stop: the radio down" until_true 4 wifi_down
    new_boot
    mkroot v1_wifi_quit "wait 1 segv"
    wifi_root
    echo "$(v1_id) 3" > "$root/data/funeos/crashnet"
    wifi_run up > /dev/null
    launch
    expect "crash net: launcher ended" until_true 30 no_lock_after 3
    expect "crash net: no funeos after" grep -q "crashed again after recovery, no funeos" "$root/tmp/funeos/funeos.log"
    expect "crash net: the radio down" until_true 4 wifi_down
    finish v1_wifi_quit
}

data_root() {
    rm -rf "$root/data"
    if [[ $fam == x1600 ]]; then
        mkdir -p "$root/usr/data"
        ln -s usr/data "$root/data"
    else
        mkdir -p "$root/data"
    fi
    mkdir -p "$root/dev"
    cp "$s35" "$root/etc/init.d/S35"
    mkdir -p "$root/proc/sys/fs"
    echo 0 > "$root/proc/sys/fs/protected_symlinks"
    echo 0 > "$root/proc/sys/fs/protected_hardlinks"
    rm -rf "$root/tmp/funeos"
    dat=$(readlink -f "$root/data")
    echo "ubi1_0 $dat ubifs rw,sync 0 0" > "$root/proc/mounts"
}

old_dir() {
    local o=$dat/flatdap
    mkdir -p "$o/eq/graphic" "$o/bt/lib/bluetooth/02:11:22:33:44:55" "$o/bt/lib/bluealsa" "$o/wifi" "$o/dev"
    printf 'eqHeadphones=%s\nvolume=60\n' "/data/flatdap/eq/HD 650.txt" > "$o/settings.ini"
    echo '{"track":4,"position":1200}' > "$o/state.json"
    printf 'preamp -3\n' > "$o/eq/HD 650.txt"
    printf '[General]\nName=DT 770\n' > "$o/bt/lib/bluetooth/02:11:22:33:44:55/info"
    printf 'ctrl_interface=/run/flatdap-wifi/ctrl\n' > "$o/wifi/wpa_supplicant.conf"
    head -c 4096 /dev/urandom > "$o/library.bin"
    head -c 512 /dev/urandom > "$o/playlists.bin"
    : > "$o/dev/log"
}

dsums() { (cd "$1" 2> /dev/null && find . -type f ! -name .funeos-dir -exec md5sum {} + | LC_ALL=C sort -k2); }
dlist() { (cd "$dat" && find . -printf '%p %y %l\n' | LC_ALL=C sort); }
dlink() { [[ -L $dat/flatdap && $(readlink "$dat/flatdap") == funeos ]]; }
dmarked() { [[ -f $dat/funeos/.funeos-dir ]]; }
dreal() { [[ -d $1 && ! -L $1 ]]; }
dkmsg() { grep -q "$1" "$root/dev/kmsg" 2> /dev/null; }
s35_run() {
    rm -f "$root/tmp/funeos/funeos-data-done"
    bb "$root/etc/init.d/S35" start
}

data_move() {
    local want before rc
    mkroot "$1"
    data_root
    old_dir
    want=$(dsums "$dat/flatdap")
    s35_run
    rc=$?
    expect "O: exit 0" eq "$rc" 0
    expect "O: symlink and hardlink protection on" eq "$(cat "$root/proc/sys/fs/protected_symlinks" \
        "$root/proc/sys/fs/protected_hardlinks" | tr '\n' ' ')" "1 1 "
    expect "O: the run dir is made 755" eq "$(stat -c %a "$root/tmp/funeos")" 755
    expect "O: files moved" eq "$(dsums "$dat/funeos")" "$want"
    expect "O: marker" dmarked
    expect "O: link" dlink
    expect "O: no kmsg" test ! -e "$root/dev/kmsg"
    before=$(dlist)
    s35_run
    expect "second run: no change" eq "$(dlist)" "$before"
    expect "second run: no kmsg" test ! -e "$root/dev/kmsg"
    rm -rf "$dat/funeos" "$dat/flatdap"
    s35_run
    expect "X: nothing made" eq "$(ls -A "$dat")" ""
    mkdir "$dat/funeos"
    echo volume=5 > "$dat/funeos/settings.ini"
    s35_run
    expect "N: marker" dmarked
    expect "N: link" dlink
    before=$(dlist)
    s35_run
    expect "L: no change" eq "$(dlist)" "$before"
    rm -rf "$dat/funeos" "$dat/flatdap"
    old_dir
    want=$(dsums "$dat/flatdap")
    : > "$root/proc/mounts"
    s35_run
    rc=$?
    expect "unmounted: exit 0" eq "$rc" 0
    expect "unmounted: not moved" dreal "$dat/flatdap"
    expect "unmounted: no new dir" test ! -e "$dat/funeos"
    finish "$1"
}

data_both() {
    local want old
    mkroot "$1"
    data_root
    old_dir
    want=$(dsums "$dat/flatdap")
    mkdir -p "$dat/funeos"
    echo 1 > "$dat/funeos/runs"
    echo '{"track":1}' > "$dat/funeos/state.json"
    echo volume=0 > "$dat/funeos/settings.ini"
    s35_run
    expect "B unmarked: the old dir wins" eq "$(dsums "$dat/funeos")" "$want"
    expect "B unmarked: stray aside" eq "$(cat "$dat/funeos.stray.1/settings.ini" 2> /dev/null)" volume=0
    expect "B unmarked: marker" dmarked
    expect "B unmarked: link" dlink
    expect "B unmarked: logged" dkmsg "moved to /data/funeos.stray.1"
    rm -f "$dat/flatdap" "$root/dev/kmsg"
    mkdir "$dat/flatdap"
    echo volume=10 > "$dat/flatdap/settings.ini"
    old=$(dsums "$dat/flatdap")
    s35_run
    expect "B marked: new dir kept" eq "$(dsums "$dat/funeos")" "$want"
    expect "B marked: old dir kept" eq "$(dsums "$dat/flatdap")" "$old"
    expect "B marked: no second stray" test ! -e "$dat/funeos.stray.2"
    expect "B marked: logged" dkmsg "both present, /data/funeos kept"
    rm -rf "$dat/flatdap"
    s35_run
    expect "cut before the link: link" dlink
    expect "cut before the link: files kept" eq "$(dsums "$dat/funeos")" "$want"
    rm -rf "$dat/funeos" "$dat/flatdap" "$dat/funeos.stray.1" "$root/dev/kmsg"
    old_dir
    want=$(dsums "$dat/flatdap")
    mkdir "$dat/other"
    ln -s other "$dat/funeos"
    s35_run
    expect "live link: old dir unchanged" eq "$(dsums "$dat/flatdap")" "$want"
    expect "live link: target stays empty" eq "$(ls -A "$dat/other")" ""
    expect "live link: logged" dkmsg "not a directory"
    rm -f "$dat/funeos" "$root/dev/kmsg"
    echo x > "$dat/funeos"
    s35_run
    expect "file: old dir unchanged" eq "$(dsums "$dat/flatdap")" "$want"
    expect "file: kept" eq "$(cat "$dat/funeos")" x
    expect "file: logged" dkmsg "not a directory"
    finish "$1"
}

data_early() {
    local want
    mkroot "$1"
    data_root
    old_dir
    if [[ $fam == x1600 ]]; then
        echo "1 $(v1_id)" > "$dat/flatdap/runs"
    else
        echo 1 > "$dat/flatdap/runs"
    fi
    want=$(dsums "$dat/flatdap")
    launch
    expect "launcher first: started" until_true 8 starts_ge 1
    expect "launcher first: fresh runs" eq "$(started_with 1 | sed 's/.* runs=\([0-9]*\) .*/\1/')" 1
    expect "launcher first: a new dir" test -f "$dat/funeos/runs"
    new_boot
    s35_run
    expect "stray aside" test -f "$dat/funeos.stray.1/runs"
    expect "the old dir moved" eq "$(dsums "$dat/funeos")" "$want"
    launch
    expect "next boot: started" until_true 8 starts_ge 2
    expect "next boot: runs read from the moved dir" eq "$(started_with 2 | sed 's/.* runs=\([0-9]*\) .*/\1/')" 2
    finish "$1"
}

data_v020() {
    local want
    mkroot "$1"
    data_root
    old_dir
    if [[ $fam == x1600 ]]; then
        echo "3 $(v1_id)" > "$dat/flatdap/runs"
        echo "$(v1_id) 3" > "$dat/flatdap/crashnet"
        echo 0 > "$dat/flatdap/kboot"
    else
        echo 1 > "$dat/flatdap/runs"
    fi
    want=$(dsums "$dat/flatdap")
    s35_run
    expect "v0.2.0 dir moved" eq "$(dsums "$dat/funeos")" "$want"
    expect "link" dlink
    launch
    if [[ $fam == x1600 ]]; then
        expect "crash net read: logged" until_true 8 grep -q "crashed again after recovery, no funeos" "$root/tmp/funeos/funeos.log"
        expect "crash net read: launcher ended" until_true 8 no_lock
        expect "crash net read: no start" eq "$(starts)" 0
        expect "crash net read: record kept" eq "$(cat "$dat/funeos/crashnet")" "$(v1_id) 3"
    else
        expect "runs read: started" until_true 8 starts_ge 1
        expect "runs read: n 2" eq "$(started_with 1 | sed 's/.* runs=\([0-9]*\) .*/\1/')" 2
    fi
    finish "$1"
}

t_data_move() { data_move data_move; }
t_v1_data_move() { data_move v1_data_move; }
t_data_both() { data_both data_both; }
t_v1_data_both() { data_both v1_data_both; }
t_data_early() { data_early data_early; }
t_v1_data_early() { data_early v1_data_early; }
t_data_v020() { data_v020 data_v020; }
t_v1_data_v020() { data_v020 v1_data_v020; }

child_pids() {
    local f
    for f in "$root"/ev/pid.*; do
        [[ -e $f ]] && alive "$(cat "$f")" && cat "$f"
    done
}

view_task() {
    local v=$1 p=$2 tid=$3 st=$4 w=$5 pend=${6:-0000000000000000} sig=${7:-0000000000000000}
    mkdir -p "$v/$p/task/$tid"
    echo "$tid (funeos) $st 1 1 1" > "$v/$p/task/$tid/stat.tmp" && mv "$v/$p/task/$tid/stat.tmp" "$v/$p/task/$tid/stat"
    printf '%s' "$w" > "$v/$p/task/$tid/wchan"
    printf 'Name:\tfuneos\nState:\t%s\nSigPnd:\t%s\nShdPnd:\t%s\n' "$st" "$sig" "$pend" > "$v/$p/task/$tid/status"
}

tasks_feeder() {
    local mode=$1 keep=${2:-0} v=$root/view k=0 p q w gone
    declare -A since
    mkdir -p "$v"
    while [[ -e $root/ev/feed ]]; do
        k=$((k + 1))
        for p in $(child_pids); do
            since[$p]=0
            w=vfat_lookup
            [[ $mode == moving ]] && w=fat_wchan_$k
            [[ ($mode == slow || $mode == kpslow) && $(((SECONDS / 20) % 2)) == 1 ]] && w=fat_get_cluster
            case $mode in
                d|moving|slow)
                    view_task "$v" "$p" "$p" D "$w"
                    view_task "$v" "$p" $((p + 1000000)) S futex_wait_queue_me
                    ;;
                kpslow)
                    view_task "$v" "$p" "$p" D "$w" 0000000000000100
                    view_task "$v" "$p" $((p + 1000000)) S futex_wait_queue_me 0000000000000100
                    ;;
                kpsig)
                    view_task "$v" "$p" "$p" S do_wait 0000000000000000 0000000000000100
                    view_task "$v" "$p" $((p + 1000000)) R 0 0000000000000000 0000000000000100
                    ;;
                other|stuck)
                    view_task "$v" "$p" "$p" S futex_wait_queue_me
                    view_task "$v" "$p" $((p + 1000000)) D vfat_lookup
                    ;;
                rs)
                    view_task "$v" "$p" "$p" S do_wait
                    view_task "$v" "$p" $((p + 1000000)) R 0
                    ;;
                kpend)
                    view_task "$v" "$p" "$p" S do_wait 0000000000000100
                    view_task "$v" "$p" $((p + 1000000)) R 0 0000000000000100
                    ;;
                usr1)
                    view_task "$v" "$p" "$p" S do_wait 0000000000000200
                    view_task "$v" "$p" $((p + 1000000)) R 0 0000000000000200
                    ;;
            esac
            [[ -e $v/$p/task/$p/stack ]] ||
                printf '[<0>] vfat_lookup+0x1/0x2\n[<0>] lookup_slow+0x3/0x4\n' > "$v/$p/task/$p/stack"
        done
        for q in "$v"/*; do
            [[ -d $q/task ]] || continue
            q=${q##*/}
            alive "$q" && continue
            if [[ $mode == stuck ]]; then
                view_task "$v" "$q" "$q" Z 0
                continue
            fi
            if [[ $mode == slow || $mode == kpslow ]]; then
                w=vfat_lookup
                [[ $(((SECONDS / 20) % 2)) == 1 ]] && w=fat_get_cluster
                view_task "$v" "$q" "$q" D "$w" "$([[ $mode == kpslow ]] && echo 0000000000000100)"
            fi
            gone=${since[$q]:-0}
            since[$q]=$((gone + 1))
            ((gone >= keep * 10)) && rm -rf "${v:?}/$q"
        done
        sleep 0.1
    done
}

feed() {
    : > "$root/ev/feed"
    lproc=$root/view
    (tasks_feeder "$@") &
}

unfeed() { rm -f "$root/ev/feed"; }
logged() {
    local n
    n=$(grep -c -- "$1" "$root/tmp/funeos/funeos.log" 2>/dev/null)
    echo "${n:-0}"
}
logged_ge() { (($(logged "$1") >= $2)); }

hang_dump_t() {
    local name=$1 l
    mkroot "$name"
    plan "wait 2 hang" "wait 2 hang" "run"
    setn 0
    feed other
    launch
    expect "second start" until_true 30 starts_ge 2
    l=$root/tmp/funeos/funeos.log
    expect "a hang task line per task before the kill" awk '/hang task/ {h++} /killing/ && h >= 2 {ok = 1} END {exit !ok}' "$l"
    expect "the main task with its comm, state and wchan" grep -q "hang task [0-9]* (funeos) S futex_wait_queue_me" "$l"
    expect "the D task counted" grep -q "hang d_tasks 1" "$l"
    expect "stack lines" grep -q "hang stack [0-9]* \[<0>\] vfat_lookup" "$l"
    expect "hang.log holds the dump" grep -q "hang d_tasks 1" "$root/data/funeos/hang.log"
    expect "hang.log holds the log tail" grep -q "start [0-9]* .* n 1" "$root/data/funeos/hang.log"
    expect "third start" until_true 30 starts_ge 3
    expect "a second hang moves the first to hang.log.1" test -s "$root/data/funeos/hang.log.1"
    expect "hang.log.1 holds the first dump" grep -q "hang d_tasks 1" "$root/data/funeos/hang.log.1"
    unfeed
    finish "$name"
}
t_hang_dump() { hang_dump_t hang_dump; }
t_v1_hang_dump() { hang_dump_t v1_hang_dump; }

hang_d() {
    local name=$1
    mkroot "$name"
    plan "wait 2 hang"
    setn 0
    feed d
    launch
    expect "second start" until_true 30 starts_ge 2
    expect "runs unchanged at the second start" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "crashes raised" eq "$(crashes)" 1
    expect "the hang in D line" grep -q "exit [0-9]*, hang in D, c 1, not counted for the crash net" "$root/tmp/funeos/funeos.log"
    expect "fourth start" until_true 50 starts_ge 4
    expect "three hangs in D never reach the crash net" eq "$(logged "n [0-9]*, crash net\|n [0-9]*, recovery")" 0
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "sixth start" until_true 50 starts_ge 6
    expect "five give --safe" eq "$(started_with 6 | cut -d' ' -f3)" "args=[--safe]"
    unfeed
    finish "$name"
}
t_hang_d() { hang_d hang_d; }
t_v1_hang_d() { hang_d v1_hang_d; }

hang_counted() {
    local name=$1 mode=$2 keep=$3
    mkroot "$name"
    plan "wait 2 hang" "run"
    setn 0
    feed "$mode" "$keep"
    launch
    expect "second start" until_true 30 starts_ge 2
    expect "runs raised" eq "$(started_with 2 | cut -d' ' -f4)" "runs=2"
    expect "no hang in D line" eq "$(logged "hang in D")" 0
    unfeed
    finish "$name"
}
t_hang_d_transient() { hang_counted hang_d_transient moving 0; }
t_v1_hang_d_transient() { hang_counted v1_hang_d_transient moving 0; }
t_hang_s_other_d() { hang_counted hang_s_other_d other 0; }
t_v1_hang_s_other_d() { hang_counted v1_hang_s_other_d other 0; }
t_hang_r() { hang_counted hang_r rs 0; }
t_v1_hang_r() { hang_counted v1_hang_r rs 0; }

hang_d_after() {
    local name=$1
    mkroot "$name"
    plan "wait 2 hang" "run"
    setn 0
    feed moving 4
    launch
    expect "second start" until_true 40 starts_ge 2
    expect "runs unchanged" eq "$(started_with 2 | cut -d' ' -f4)" "runs=1"
    expect "the hang in D line" eq "$(logged "hang in D")" 1
    unfeed
    finish "$name"
}
t_hang_d_after() { hang_d_after hang_d_after; }
t_v1_hang_d_after() { hang_d_after v1_hang_d_after; }

exit_137_d() {
    local name=$1
    mkroot "$name"
    plan "wait 2 exit 137" "run"
    setn 0
    feed d
    launch
    expect "second start" until_true 30 starts_ge 2
    expect "runs raised" eq "$(started_with 2 | cut -d' ' -f4)" "runs=2"
    expect "no hang in D line" eq "$(logged "hang in D")" 0
    unfeed
    finish "$name"
}
t_exit_137_d() { exit_137_d exit_137_d; }
t_v1_exit_137_d() { exit_137_d v1_exit_137_d; }

dreboot_t() {
    local name=$1 how=$2 mode=d which=reboot
    mkroot "$name"
    plan "wait 2 hang" "run"
    setn 0
    [[ $how == bound ]] && echo $(($(date +%s) - 600)) > "$root/data/funeos/dreboot"
    [[ $how == wchan ]] && mode=slow
    [[ $how == off ]] && which=poweroff
    feed "$mode" 9999
    launch
    expect "killed" until_true 30 logged_ge "killing" 1
    [[ $how == off ]] && : > "$root/tmp/funeos/funeos.poweroff"
    expect "alive after kill at 10 s" until_true 25 logged_ge "alive after kill" 1
    case $how in
        reboot|off)
            expect "a $which after 60 s in D" until_true 80 test -s "$root/ev/$which.args"
            expect "$which -n -f once" eq "$(cat "$root/ev/$which.args" 2>/dev/null)" "-n -f"
            [[ $how == off ]] && expect "no reboot" test ! -e "$root/ev/reboot.args"
            expect "/data synced" eq "$(cat "$root/ev/funeos-syncfs.args" 2>/dev/null)" "$root/data"
            expect "the stamp written" test -s "$root/data/funeos/dreboot"
            [[ $fam == x1600 ]] && expect "the message" grep -qF "card not responding, restarting" "$root/ev/funeos-fbmsg"
            ;;
        bound)
            expect "held off" until_true 80 logged_ge "reboot held off" 1
            expect "no reboot" test ! -e "$root/ev/reboot.args"
            expect "the 60 s lines go on" until_true 70 logged_ge "alive after kill" 2
            ;;
        wchan)
            sleep 70
            expect "a wchan change restarts the count: no reboot" test ! -e "$root/ev/reboot.args"
            ;;
    esac
    unfeed
    rm -rf "$root/view"
    if [[ $how == off ]]; then
        expect "the task gone: the poweroff path ends the launcher" until_true 20 no_lock
    else
        expect "the task gone: the child restarts" until_true 20 starts_ge 2
    fi
    finish "$name"
}
t_dreboot() { dreboot_t dreboot reboot; }
t_v1_dreboot() { dreboot_t v1_dreboot reboot; }
t_dreboot_off() { dreboot_t dreboot_off off; }
t_v1_dreboot_off() { dreboot_t v1_dreboot_off off; }
t_dreboot_bound() { dreboot_t dreboot_bound bound; }
t_v1_dreboot_bound() { dreboot_t v1_dreboot_bound bound; }
t_dreboot_wchan() { dreboot_t dreboot_wchan wchan; }
t_v1_dreboot_wchan() { dreboot_t v1_dreboot_wchan wchan; }

kill_pend_t() {
    local name=$1 how=$2 mode=kpend keep=9999
    mkroot "$name"
    plan "wait 2 hang" "run"
    setn 0
    [[ $how == gone ]] && keep=30
    [[ $how == usr1 ]] && mode=usr1
    [[ $how == dslow ]] && mode=kpslow
    [[ $how == sig ]] && mode=kpsig
    feed "$mode" "$keep"
    launch
    expect "killed" until_true 30 logged_ge "killing" 1
    case $how in
        reboot|sig)
            expect "a reboot after 60 s with SIGKILL pending" until_true 85 test -s "$root/ev/reboot.args"
            expect "the kill pending line" grep -q "kill pending for 60 s, rebooting" "$root/tmp/funeos/funeos.log"
            expect "tefail raised" eq "$(cat "$root/data/funeos/tefail" 2>/dev/null)" 1
            expect "the boot mark for the next start" test -e "$root/data/funeos/tefail.boot"
            expect "/data synced" eq "$(cat "$root/ev/funeos-syncfs.args" 2>/dev/null)" "$root/data"
            expect "no card message" test ! -e "$root/ev/funeos-fbmsg"
            ;;
        gone|usr1|dslow)
            sleep 70
            expect "no reboot" test ! -e "$root/ev/reboot.args"
            expect "no tefail" test ! -e "$root/data/funeos/tefail"
            [[ $how == dslow ]] && expect "no kill pending line" eq "$(logged "kill pending")" 0
            ;;
    esac
    unfeed
    rm -rf "$root/view"
    expect "the task gone: the child restarts" until_true 20 starts_ge 2
    finish "$name"
}
t_kill_pend() { kill_pend_t kill_pend reboot; }
t_v1_kill_pend() { kill_pend_t v1_kill_pend reboot; }
t_kill_pend_gone() { kill_pend_t kill_pend_gone gone; }
t_v1_kill_pend_gone() { kill_pend_t v1_kill_pend_gone gone; }
t_kill_pend_usr1() { kill_pend_t kill_pend_usr1 usr1; }
t_v1_kill_pend_usr1() { kill_pend_t v1_kill_pend_usr1 usr1; }
t_kill_pend_dslow() { kill_pend_t kill_pend_dslow dslow; }
t_v1_kill_pend_dslow() { kill_pend_t v1_kill_pend_dslow dslow; }
t_kill_pend_sig() { kill_pend_t kill_pend_sig sig; }
t_v1_kill_pend_sig() { kill_pend_t v1_kill_pend_sig sig; }

tefail_is() { [[ $(cat "$root/data/funeos/tefail" 2>/dev/null) == "$1" ]]; }

tefail_healthy_t() {
    local name=$1 how=$2
    mkroot "$name"
    echo 1 > "$root/data/funeos/tefail"
    : > "$root/data/funeos/tefail.session"
    [[ $how == boot ]] && : > "$root/data/funeos/tefail.boot"
    if [[ $how == trip ]]; then
        plan "tetrip healthy run"
    else
        plan "healthy run"
    fi
    setn 0
    launch
    expect "healthy" until_true 30 logged_ge "healthy" 1
    sleep 3
    if [[ $how == trip ]]; then
        expect "a trip in this session keeps tefail at the healthy point" tefail_is 2
    elif [[ $how == boot ]]; then
        expect "a kill pending reboot keeps tefail through the first start" tefail_is 1
        expect "the boot mark became the session mark" test -e "$root/data/funeos/tefail.session" -a ! -e "$root/data/funeos/tefail.boot"
    else
        expect "the last session's mark removed at start, tefail cleared at the healthy point" tefail_is 0
    fi
    finish "$name"
}
t_tefail_healthy() { tefail_healthy_t tefail_healthy clear; }
t_v1_tefail_healthy() { tefail_healthy_t v1_tefail_healthy clear; }
t_tefail_trip() { tefail_healthy_t tefail_trip trip; }
t_v1_tefail_trip() { tefail_healthy_t v1_tefail_trip trip; }
t_tefail_boot() { tefail_healthy_t tefail_boot boot; }
t_v1_tefail_boot() { tefail_healthy_t v1_tefail_boot boot; }

kill_stuck_leader() {
    local name=$1 p
    mkroot "$name"
    plan "wait 2 hang" "run"
    setn 0
    printf '#!/bin/bash\nexit 0\n' > "$root/bin/kill"
    feed stuck
    launch
    expect "killed" until_true 30 logged_ge "killing" 1
    expect "alive after kill at 10 s" until_true 25 logged_ge "alive after kill" 1
    expect "no restart while a task lives" eq "$(starts)" 1
    unfeed
    sleep 0.3
    rm -rf "$root/view"
    for p in $(child_pids); do kill -9 "$p"; done
    expect "the task gone: the child restarts" until_true 20 starts_ge 2
    finish "$name"
}
t_kill_stuck_leader() { kill_stuck_leader kill_stuck_leader; }
t_v1_kill_stuck_leader() { kill_stuck_leader v1_kill_stuck_leader; }

alive_no_cmdline() {
    local name=$1 p
    mkroot "$name"
    plan "wait 4 hang" "run"
    setn 0
    lproc=$root/view
    mkdir -p "$lproc"
    launch
    expect "started" until_true 8 starts_ge 1
    for p in $(child_pids); do
        mkdir -p "$lproc/$p"
        mkfifo "$lproc/$p/cmdline"
    done
    expect "the watch loop kills on the missing heartbeat with cmdline a fifo" until_true 40 starts_ge 2
    finish "$name"
}
t_alive_no_cmdline() { alive_no_cmdline alive_no_cmdline; }
t_v1_alive_no_cmdline() { alive_no_cmdline v1_alive_no_cmdline; }

vfat_opts() {
    local b=$1 h o
    h=$(sed -n 's/.*kVfatData = "\(.*\)";/\1/p' "$repo/player/board/$b.h")
    o=$("$repo/build/vfatopts.sh" "$b")
    expect "the $b vfat.opts equals kVfatData: [$h] [$o]" eq "$h" "$o"
    expect "the $b vfat.opts names a codepage and iocharset" grep -q "codepage=.*iocharset=" <<< "$o"
}

t_vfat_opts() {
    mkroot vfat_opts
    vfat_opts ap80
    finish vfat_opts
}

t_v1_vfat_opts() {
    local sd
    mkroot v1_vfat_opts
    vfat_opts "$board"
    sd=$root/usr/data/mnt/sd_0
    card_case
    : > "$root/dev/mmcblk0"
    : > "$root/dev/mmcblk0p1"
    launch
    expect "vfat.opts: started" until_true 8 starts_ge 1
    expect "the launcher mounts with vfat.opts" eq "$(cat "$root/ev/mount")" \
        "-t vfat -o $(cat "$root/etc/funeos/vfat.opts") $root/dev/mmcblk0p1 $sd"
    finish v1_vfat_opts
}


petter() {
    ("$root/usr/bin/funeos-wdt" < /dev/null > /dev/null 2>&1 &)
    until_true 5 test -s "$root/tmp/funeos/funeos-wdt.pid"
    wdt=$(cat "$root/tmp/funeos/funeos-wdt.pid")
}
same_lines() { [[ $(grep "funeos.sh\[[0-9]*\]: " "$root/dev/pmsg0" 2>/dev/null) == "$(grep "funeos.sh\[[0-9]*\]: " "$root/tmp/funeos/funeos.log")" ]]; }
order_is() { [[ $(cut -d' ' -f1 "$root/ev/order" 2>/dev/null | tr '\n' ' ') == "$1" ]]; }

pmsg_say() {
    local name=$1
    mkroot "$name"
    mkdir -p "$root/dev"
    : > "$root/dev/pmsg0"
    setn 0
    launch
    expect "started" until_true 8 starts_ge 1
    expect "the start line in pmsg" until_true 8 grep -q "funeos.sh\[[0-9]*\]: start [0-9]* " "$root/dev/pmsg0"
    expect "pmsg holds every log line" until_true 5 same_lines
    finish "$name"
}
t_pmsg_say() { pmsg_say pmsg_say; }
t_v1_pmsg_say() { pmsg_say v1_pmsg_say; }

pmsg_absent() {
    local name=$1
    mkroot "$name"
    rm -f "$root/dev/pmsg0"
    setn 0
    launch
    expect "started" until_true 8 starts_ge 1
    expect "the start line in the log" until_true 8 grep -q "funeos.sh\[[0-9]*\]: start [0-9]* " "$root/tmp/funeos/funeos.log"
    expect "no pmsg file made" test ! -e "$root/dev/pmsg0"
    finish "$name"
}
t_pmsg_absent() { pmsg_absent pmsg_absent; }
t_v1_pmsg_absent() { pmsg_absent v1_pmsg_absent; }

dreboot_trail() {
    local name=$1 how=$2 which=reboot other
    mkroot "$name"
    mkdir -p "$root/dev"
    : > "$root/dev/pmsg0"
    plan "wait 2 hang" "run"
    setn 0
    case $how in
        petter|off) petter ;;
        other)
            bash -c 'exec -a funeos-other sleep 300' &
            other=$!
            echo "$other" > "$root/tmp/funeos/funeos-wdt.pid"
            ;;
    esac
    [[ $how == off ]] && which=poweroff
    feed d 9999
    launch
    expect "killed" until_true 30 logged_ge "killing" 1
    [[ $how == off ]] && : > "$root/tmp/funeos/funeos.poweroff"
    expect "a $which after 60 s in D" until_true 100 test -s "$root/ev/$which.args"
    expect "$which -n -f" eq "$(cat "$root/ev/$which.args" 2>/dev/null)" "-n -f"
    expect "sysrq w written" eq "$(cat "$root/proc/sysrq-trigger")" w
    expect "dmesg appended to hang.log" grep -q "^fake kernel log$" "$root/data/funeos/hang.log"
    expect "the dreboot line in pmsg" grep -q " funeos.sh\[[0-9]*\]: dreboot$" "$root/dev/pmsg0"
    expect "order: dmesg after sysrq, syncfs, then $which" order_is "dmesg funeos-syncfs $which "
    expect "dmesg ran after the sysrq write" grep -qx "dmesg sysrq:w" "$root/ev/order"
    expect "the pmsg line before the sync" grep -q "^funeos-syncfs pmsg:funeos.sh\[[0-9]*\]: dreboot$" "$root/ev/order"
    case $how in
        petter)
            expect "the petter killed before the reboot" grep -qx "reboot petter:dead" "$root/ev/order"
            expect "KILL, not TERM" test ! -e "$root/ev/wdt"
            expect "the pidfile left by the KILL" test -s "$root/tmp/funeos/funeos-wdt.pid"
            ;;
        off)
            expect "the petter stopped before the poweroff" grep -qx "poweroff petter:dead" "$root/ev/order"
            expect "TERM, not KILL" grep -qx term "$root/ev/wdt"
            expect "no reboot" test ! -e "$root/ev/reboot.args"
            ;;
        other)
            expect "a pid that is not funeos-wdt is left alone" alive "$other"
            kill "$other"
            ;;
    esac
    unfeed
    finish "$name"
}
t_dreboot_order() { dreboot_trail dreboot_order petter; }
t_v1_dreboot_order() { dreboot_trail v1_dreboot_order petter; }
t_dreboot_nopetter() { dreboot_trail dreboot_nopetter other; }
t_v1_dreboot_nopetter() { dreboot_trail v1_dreboot_nopetter other; }
t_dreboot_poweroff_term() { dreboot_trail dreboot_poweroff_term off; }
t_v1_dreboot_poweroff_term() { dreboot_trail v1_dreboot_poweroff_term off; }

poweroff_petter() {
    local name=$1
    mkroot "$name" "wait 2 poweroff"
    setn 1
    petter
    launch
    expect "started" until_true 8 starts_ge 1
    expect "launcher ended" until_true 12 no_lock
    expect "poweroff run" until_true 5 test -s "$root/ev/poweroff"
    expect "the petter stopped first" grep -qx "poweroff petter:dead" "$root/ev/order"
    expect "TERM, not KILL" grep -qx term "$root/ev/wdt"
    expect "an orderly poweroff" eq "$(cat "$root/ev/poweroff.args")" ""
    finish "$name"
}
t_poweroff_petter() { poweroff_petter poweroff_petter; }
t_v1_poweroff_petter() { poweroff_petter v1_poweroff_petter; }

logo_root() {
    mkroot "$1"
    mkdir -p "$root/dev" "$root/etc/funeos" "$root/usr/sbin" "$root/data/funeos/dev"
    cp "$repo/overlay/player/etc/init.d/S36_funeos_logo" "$root/etc/init.d/S36"
    cp "$repo/overlay/player/etc/funeos/logo.raw" "$root/etc/funeos/logo.raw"
    printf '%s\n' 'dev:    size   erasesize  name' 'mtd0: 00080000 00020000 "uboot"' \
        "mtd1: 00280000 ${2:-00020000} \"logo\"" 'mtd2: 00600000 00020000 "kernel"' > "$root/proc/mtd"
    echo "console=ttyS2,115200n8 sn_no=00000000000000000000000000000000 bt_mac=021122334455 wifi_mac=xxxxxxxxxxxx rw" \
        > "$root/proc/cmdline"
    head -c 2621440 /dev/zero | tr '\0' '\377' > "$root/dev/mtd1"
    head -c 691200 /dev/urandom | dd of="$root/dev/mtd1" conv=notrunc status=none
    printf 021122334455021122334455 | dd of="$root/dev/mtd1" bs=1 seek=2359296 conv=notrunc status=none
    printf 'ECC failed: 0\nECC corrected: 0\nNumber of bad blocks: 0\nNumber of bbt blocks: 0\n' > "$root/ev/nanddump.out"
    cat > "$root/usr/sbin/nanddump" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/sbin/nanddump}
echo "$*" >> "$r/ev/nanddump"
if [[ $2 == 786432 && -e $r/ev/ecc.after ]]; then
    sed 's/^ECC corrected: 0$/ECC corrected: 2/' "$r/ev/nanddump.out" >&2
else
    cat "$r/ev/nanddump.out" >&2
fi
EOF
    cat > "$root/usr/sbin/flash_erase" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/sbin/flash_erase}
echo "$*" >> "$r/ev/erase"
w=$r/sys/devices/platform/jz-sfc.0/sfc_write_protect
cp "$w" "$r/ev/wp.erase" 2> /dev/null
if [[ -e $r/ev/erase.hold ]]; then
    for i in $(seq 200); do
        [[ -e $r/ev/erase.go ]] && break
        sleep 0.1
    done
fi
if [[ $(< "$w") != 0 ]]; then
    echo "flash_erase: error!: $1: MTD Erase failure"
    exit 0
fi
[[ -e $r/ev/erase.out ]] && cat "$r/ev/erase.out"
[[ -e $r/ev/erase.ro ]] && chmod 444 "$1"
if [[ -e $r/ev/erase.tail ]]; then
    printf X | dd of="$1" bs=1 seek=2000000 conv=notrunc 2> /dev/null
elif [[ ! -e $r/ev/erase.none ]]; then
    head -c $(($3 * 131072)) /dev/zero | tr '\0' '\377' | dd of="$1" bs=131072 seek=$(($2 / 131072)) conv=notrunc 2> /dev/null
fi
[[ -e $r/ev/erase.reprotect ]] && echo 1 > "$w"
exit "$(cat "$r/ev/erase.rc" 2> /dev/null || echo 0)"
EOF
    mkdir -p "$root/sys/devices/platform/jz-sfc.0" "$root/sys/bus/platform/devices" "$root/fakebin"
    echo protected > "$root/sys/devices/platform/jz-sfc.0/sfc_write_protect"
    ln -s ../../../devices/platform/jz-sfc.0 "$root/sys/bus/platform/devices/jz-sfc.0"
    wpf=$root/sys/devices/platform/jz-sfc.0/sfc_write_protect
    cat > "$root/fakebin/cat" <<'EOF'
#!/bin/bash
if [[ $# == 1 && $1 == */sfc_write_protect ]]; then
    r=${1%/sys/*}
    v=$(< "$1")
    echo "$v" >> "$r/ev/wp.reads"
    if [[ -e $r/ev/wp.stuck && $(wc -l < "$r/ev/wp.reads") -gt 1 ]]; then
        echo unprotected
    elif [[ $v == 1 || $v == protected ]]; then
        echo protected
    else
        echo unprotected
    fi
    exit 0
fi
exec "$FUNEOS_TEST_BUSYBOX" cat "$@"
EOF
    cat > "$root/fakebin/dd" <<'EOF'
#!/bin/bash
r=$FUNEOS_ROOT
o=
for a in "$@"; do
    [[ $a == of=* ]] && o=${a#of=}
done
if [[ $o == "$r"/dev/mtd* && $(< "$r/sys/devices/platform/jz-sfc.0/sfc_write_protect") != 0 ]]; then
    echo "dd: error writing '$o': Input/output error" >&2
    exit 1
fi
exec "$FUNEOS_TEST_BUSYBOX" dd "$@"
EOF
    chmod 755 "$root/fakebin/cat" "$root/fakebin/dd"
    chmod 755 "$root/usr/sbin/nanddump" "$root/usr/sbin/flash_erase"
    tail0=$(ltail)
    head0=$(lhead)
    want=$(head -c 691200 "$root/etc/funeos/logo.raw" | md5sum)
}

logo_run() {
    env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" PATH="$root/fakebin:$bbdir" \
        "$bbdir/busybox" sh "$root/etc/init.d/S36" start
    lrc=$?
    sleep "${1:-1}"
}

lkmsg() { grep -c "^funeos-logo: " "$root/dev/kmsg" 2> /dev/null || echo 0; }
lerases() { wc -l < "$root/ev/erase" 2> /dev/null || echo 0; }
lhead() { head -c 691200 "$root/dev/mtd1" | md5sum; }
ltail() { tail -c +786433 "$root/dev/mtd1" | md5sum; }
lsaid() { grep -qx "funeos-logo: $1" "$root/dev/kmsg" 2> /dev/null; }
lgone() { ! pgrep -f "$root/etc/init.d/S36 write" > /dev/null; }
lwp_on() { [[ $(< "$wpf") == 1 || $(< "$wpf") == protected ]]; }
lwp_restored() { [[ $(< "$wpf") == 1 ]]; }
lmarked() { [[ $(cat "$root/data/funeos/logo.fail" 2> /dev/null) == "$(md5sum < "$root/etc/funeos/logo.raw" | cut -d ' ' -f 1)" ]]; }

logo_refused() {
    expect "exit 0" eq "$lrc" 0
    expect "kmsg: $1" until_true 10 lsaid "$1, logo left"
    expect "marker" lmarked
    expect "write protect on" lwp_on
    expect "blocks 6 to 19 untouched" eq "$(ltail)" "$tail0"
    logo_run
    expect "second boot: one kmsg line" eq "$(lkmsg)" 1
}

logo_untouched() {
    expect "exit 0" eq "$lrc" 0
    expect "no erase" eq "$(lerases)" 0
    expect "flash unchanged" eq "$(lhead)" "$head0"
    expect "no kmsg" eq "$(lkmsg)" 0
    expect "no marker" test ! -e "$root/data/funeos/logo.fail"
}

t_logo_write() {
    local ff
    logo_root logo_write
    ff=$(head -c 95232 /dev/zero | tr '\0' '\377' | md5sum)
    logo_run 0
    expect "exit 0" eq "$lrc" 0
    expect "logo written kmsg" until_true 10 lsaid "logo written to mtd1"
    expect "blocks 0 to 5 hold the logo" eq "$(lhead)" "$want"
    expect "the rest of block 5 is 0xff" eq "$(head -c 786432 "$root/dev/mtd1" | tail -c 95232 | md5sum)" "$ff"
    expect "blocks 6 to 19 untouched" eq "$(ltail)" "$tail0"
    expect "one erase of blocks 0 to 5" eq "$(cat "$root/ev/erase")" "$root/dev/mtd1 0 6"
    expect "no ECC warning" eq "$(lkmsg)" 1
    expect "write protect off at the erase" eq "$(cat "$root/ev/wp.erase")" 0
    expect "write protect restored" lwp_restored
    logo_run
    expect "second boot: no erase" eq "$(lerases)" 1
    expect "second boot: one kmsg line" eq "$(lkmsg)" 1
    finish logo_write
}

t_logo_ecc() {
    logo_root logo_ecc
    : > "$root/ev/ecc.after"
    logo_run 0
    expect "logo written kmsg" until_true 10 lsaid "logo written to mtd1"
    expect "ECC warning" until_true 10 lsaid "ECC corrections on mtd1 after the write"
    finish logo_ecc
}

t_logo_power_cut() {
    logo_root logo_power_cut
    head -c 300000 "$root/etc/funeos/logo.raw" | dd of="$root/dev/mtd1" conv=notrunc status=none
    logo_run 0
    expect "rewritten" until_true 10 lsaid "logo written to mtd1"
    expect "blocks 0 to 5 hold the logo" eq "$(lhead)" "$want"
    expect "no marker" test ! -e "$root/data/funeos/logo.fail"
    finish logo_power_cut
}

t_logo_nologo() {
    logo_root logo_nologo
    : > "$root/data/funeos/dev/nologo"
    logo_run
    expect "no dump" test ! -e "$root/ev/nanddump"
    logo_untouched
    finish logo_nologo
}

t_logo_nodata() {
    logo_root logo_nodata
    rm -rf "$root/data/funeos"
    logo_run
    logo_untouched
    finish logo_nodata
}

t_logo_erasesize() {
    logo_root logo_erasesize 00010000
    logo_run
    logo_untouched
    finish logo_erasesize
}

t_logo_two() {
    logo_root logo_two
    echo 'mtd6: 00280000 00020000 "logo"' >> "$root/proc/mtd"
    logo_run
    logo_untouched
    finish logo_two
}

t_logo_bad() {
    logo_root logo_bad
    sed -i 's/^Number of bad blocks: 0$/Number of bad blocks: 1/' "$root/ev/nanddump.out"
    logo_run
    logo_refused "bad blocks on mtd1"
    expect "no erase" eq "$(lerases)" 0
    expect "flash unchanged" eq "$(lhead)" "$head0"
    finish logo_bad
}

t_logo_noecc() {
    logo_root logo_noecc
    echo "No ECC status information available" > "$root/ev/nanddump.out"
    logo_run
    logo_refused "no bad block count for mtd1"
    expect "no erase" eq "$(lerases)" 0
    finish logo_noecc
}

t_logo_mac() {
    logo_root logo_mac
    sed -i 's/bt_mac=021122334455/bt_mac=021122334456/' "$root/proc/cmdline"
    logo_run
    logo_refused "block 18 of mtd1 does not hold bt_mac"
    expect "no erase" eq "$(lerases)" 0
    expect "flash unchanged" eq "$(lhead)" "$head0"
    finish logo_mac
}

t_logo_erase_bad() {
    logo_root logo_erase_bad
    echo "Skipping bad block at 00040000" > "$root/ev/erase.out"
    logo_run
    logo_refused "erase of mtd1 blocks 0 to 5 failed"
    expect "logo not written" test "$(lhead)" != "$want"
    expect "one erase" eq "$(lerases)" 1
    finish logo_erase_bad
}

t_logo_erase_fail() {
    logo_root logo_erase_fail
    echo "flash_erase: error!: /dev/mtd1: MTD Erase failure" > "$root/ev/erase.out"
    : > "$root/ev/erase.none"
    logo_run
    logo_refused "erase of mtd1 blocks 0 to 5 failed"
    expect "flash unchanged" eq "$(lhead)" "$head0"
    expect "one erase" eq "$(lerases)" 1
    expect "write protect off at the erase" eq "$(cat "$root/ev/wp.erase")" 0
    expect "write protect restored" lwp_restored
    finish logo_erase_fail
}

t_logo_erase_rc() {
    logo_root logo_erase_rc
    echo 1 > "$root/ev/erase.rc"
    logo_run
    logo_refused "erase of mtd1 blocks 0 to 5 failed"
    expect "logo not written" test "$(lhead)" != "$want"
    finish logo_erase_rc
}

t_logo_tail() {
    logo_root logo_tail
    : > "$root/ev/erase.tail"
    logo_run
    expect "kmsg" until_true 10 lsaid "blocks 6 to 19 of mtd1 changed, logo left"
    expect "marker" lmarked
    finish logo_tail
}

t_logo_readback() {
    logo_root logo_readback
    : > "$root/ev/erase.ro"
    logo_run
    expect "exit 0" eq "$lrc" 0
    expect "readback kmsg" until_true 10 lsaid "readback of mtd1 differs, logo left"
    expect "marker" lmarked
    expect "write protect restored" lwp_restored
    logo_run
    expect "second boot: no retry" eq "$(lerases)" 1
    expect "second boot: one kmsg line" eq "$(lkmsg)" 1
    rm -f "$root/data/funeos/logo.fail" "$root/ev/erase.ro"
    chmod 644 "$root/dev/mtd1"
    logo_run 0
    expect "marker removed: written" until_true 10 lsaid "logo written to mtd1"
    expect "marker removed: marker gone" test ! -e "$root/data/funeos/logo.fail"
    finish logo_readback
}

t_logo_wp_missing() {
    logo_root logo_wp_missing
    rm -f "$root/sys/bus/platform/devices/jz-sfc.0"
    logo_run
    expect "kmsg" until_true 10 lsaid "no single jz-sfc sfc_write_protect, logo left"
    expect "no erase" eq "$(lerases)" 0
    expect "flash unchanged" eq "$(lhead)" "$head0"
    finish logo_wp_missing
}

t_logo_wp_two() {
    logo_root logo_wp_two
    mkdir -p "$root/sys/devices/platform/jz-sfc.1"
    echo protected > "$root/sys/devices/platform/jz-sfc.1/sfc_write_protect"
    ln -s ../../../devices/platform/jz-sfc.1 "$root/sys/bus/platform/devices/jz-sfc.1"
    logo_run
    expect "kmsg" until_true 10 lsaid "no single jz-sfc sfc_write_protect, logo left"
    expect "no erase" eq "$(lerases)" 0
    finish logo_wp_two
}

t_logo_wp_unprotected() {
    logo_root logo_wp_unprotected
    echo 0 > "$wpf"
    logo_run
    expect "kmsg" until_true 10 lsaid "sfc_write_protect does not read protected, logo left"
    expect "no erase" eq "$(lerases)" 0
    expect "flash unchanged" eq "$(lhead)" "$head0"
    expect "left as found" eq "$(< "$wpf")" 0
    finish logo_wp_unprotected
}

t_logo_wp_stuck() {
    logo_root logo_wp_stuck
    : > "$root/ev/wp.stuck"
    logo_run 0
    expect "logo written" until_true 10 lsaid "logo written to mtd1"
    expect "kmsg: not protected after" lsaid "$root/sys/bus/platform/devices/jz-sfc.0/sfc_write_protect does not read protected"
    expect "write protect written back" lwp_restored
    finish logo_wp_stuck
}

t_logo_wp_kill() {
    local p
    logo_root logo_wp_kill
    : > "$root/ev/erase.hold"
    logo_run 0
    expect "erase started" until_true 10 test -s "$root/ev/erase"
    p=$(pgrep -f "$root/etc/init.d/S36 write")
    expect "the write job runs" test -n "$p"
    kill -TERM $p 2> /dev/null
    : > "$root/ev/erase.go"
    expect "write protect restored after TERM" until_true 10 lwp_restored
    expect "the job ends" until_true 10 lgone
    expect "no logo written" test ! -e "$root/dev/kmsg"
    expect "blocks 6 to 19 untouched" eq "$(ltail)" "$tail0"
    finish logo_wp_kill
}

t_logo_wp_reprotect() {
    logo_root logo_wp_reprotect
    : > "$root/ev/erase.reprotect"
    logo_run
    expect "kmsg" until_true 10 lsaid "readback of mtd1 differs, logo left"
    expect "marker" lmarked
    expect "write protect on" lwp_on
    expect "blocks 6 to 19 untouched" eq "$(ltail)" "$tail0"
    finish logo_wp_reprotect
}

t_logo_wp_late() {
    logo_root logo_wp_late
    sed -i -e '/^    echo 0 > "\$wp"$/d' \
        -e 's|^\(    e=\$("\$r/usr/sbin/flash_erase" "\$dev" 0 6 2>&1)\)$|\1\n    rc=$?\n    echo 0 > "$wp"\n    (exit $rc)|' \
        "$root/etc/init.d/S36"
    expect "the copy lifts after the erase" eq "$(grep -A1 'flash_erase" "$dev" 0 6' "$root/etc/init.d/S36" | tail -1)" "    rc=\$?"
    logo_run
    expect "kmsg" until_true 10 lsaid "erase of mtd1 blocks 0 to 5 failed, logo left"
    expect "flash unchanged" eq "$(lhead)" "$head0"
    expect "write protect restored" lwp_restored
    finish logo_wp_late
}

kflash=$repo/player/dev/ap80-kflash.sh
kstock=$work/stock/iso/UIMAGE.BIN

kflash_iso() {
    python3 - "$@" <<'EOF'
import hashlib, struct, sys
out, kernel, ubi = sys.argv[1:4]
k = open(kernel, "rb").read()
u = open(ubi, "rb").read()
md5 = lambda b: hashlib.md5(b).hexdigest()
upd = ("\n\nkernel={\n        name=kernel\n        file_path=autoupdate/uimage.bin\n        md5=%s\n}\n\n"
       "rootfs={\n        name=rootfs\n        full_upgrade=yes\n        file_path=autoupdate/system.ubi\n"
       "        md5=%s\n}\n" % (sys.argv[4] if len(sys.argv) > 4 else md5(k), md5(u))).encode()
files = [(b"SYSTEM.UBI;1", u), (b"UIMAGE.BIN;1", k), (b"UPDATE.TXT;1", upd)]
lba = 19
recs = []
data = b""
for name, d in files:
    recs.append((name, lba, len(d)))
    blob = d + b"\0" * (-len(d) % 2048)
    data += blob
    lba += len(blob) // 2048
def rec2(name, lba, size, flags):
    n = len(name)
    b = bytearray(33 + n + (n + 1) % 2)
    b[0] = len(b)
    b[2:6] = struct.pack("<I", lba)
    b[6:10] = struct.pack(">I", lba)
    b[10:14] = struct.pack("<I", size)
    b[14:18] = struct.pack(">I", size)
    b[25] = flags
    b[28:30] = struct.pack("<H", 1)
    b[32] = n
    b[33:33 + n] = name
    return bytes(b)
root = rec2(b"\0", 18, 2048, 2) + rec2(b"\1", 18, 2048, 2) + b"".join(rec2(n, l, s, 0) for n, l, s in recs)
root += b"\0" * (2048 - len(root))
pvd = bytearray(2048)
pvd[0] = 1
pvd[1:6] = b"CD001"
pvd[6] = 1
pvd[156:156 + 34] = rec2(b"\0", 18, 2048, 2)
term = bytearray(2048)
term[0] = 255
term[1:6] = b"CD001"
term[6] = 1
open(out, "wb").write(b"\0" * 32768 + bytes(pvd) + bytes(term) + root + data)
EOF
}

kflash_root() {
    root=$base/$1
    rm -rf "$root"
    fails=()
    mkdir -p "$root"/{tmp/funeos-devlock,dev,proc/jz/reset,sys/class/power_supply/usb,sys/class/power_supply/ac,usr/sbin,usr/bin} \
        "$root"/{sbin,data/funeos/dev,mnt/sd_0,ev,fakebin,etc/init.d,sys/devices/platform/jz-sfc.0,sys/bus/platform/devices}
    echo 1 > "$root/sys/class/power_supply/usb/online"
    echo 0 > "$root/sys/class/power_supply/ac/online"
    echo "100.00 50.00" > "$root/proc/uptime"
    echo "console=ttyS2,115200n8 bt_mac=021122334455 wifi_mac=xxxxxxxxxxxx rw" > "$root/proc/cmdline"
    echo "/dev/mmcblk0p1 $root/mnt/sd_0 exfat rw 0 0" > "$root/proc/mounts"
    printf '%s\n' 'dev:    size   erasesize  name' 'mtd0: 00080000 00020000 "uboot"' 'mtd1: 00280000 00020000 "logo"' \
        'mtd2: 00600000 00020000 "kernel"' 'mtd3: 00700000 00020000 "recovery"' 'mtd4: 04000000 00020000 "rootfs"' \
        'mtd5: 03000000 00020000 "data"' > "$root/proc/mtd"
    head -c 524288 /dev/urandom > "$root/dev/mtd0"
    head -c 2621440 /dev/urandom > "$root/dev/mtd1"
    printf 021122334455021122334455 | dd of="$root/dev/mtd1" bs=1 seek=2359296 conv=notrunc status=none
    head -c 6291456 /dev/zero | tr '\0' '\377' > "$root/dev/mtd2"
    dd if="$kstock" of="$root/dev/mtd2" conv=notrunc status=none
    head -c 7340032 /dev/urandom > "$root/dev/mtd3"
    : > "$root/dev/mtd4"
    : > "$root/dev/mtd5"
    head -c 300000 /dev/urandom > "$root/ev/system.ubi"
    kflash_iso "$root/mnt/sd_0/ap80.upt" "$kstock" "$root/ev/system.ubi"
    head -c 1500000 /dev/urandom > "$root/ev/new.img"
    printf '\047\005\031\126' | dd of="$root/ev/new.img" conv=notrunc status=none
    kmd5=$(md5sum < "$root/ev/new.img" | cut -d ' ' -f 1)
    echo '{"index":3,"position":1000,"volume":80}' > "$root/data/funeos/state.json"
    echo protected > "$root/sys/devices/platform/jz-sfc.0/sfc_write_protect"
    ln -s ../../../devices/platform/jz-sfc.0 "$root/sys/bus/platform/devices/jz-sfc.0"
    wpf=$root/sys/devices/platform/jz-sfc.0/sfc_write_protect
    printf 'ECC failed: 0\nECC corrected: 0\nNumber of bad blocks: 0\nNumber of bbt blocks: 0\n' > "$root/ev/nanddump.out"
    cat > "$root/usr/sbin/nanddump" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/sbin/nanddump}
echo "$*" >> "$r/ev/nanddump"
[[ -e $r/ev/mtd.swap ]] && sed -i 's/"kernel"/"kernelx"/; s/"rootfs"/"kernel"/' "$r/proc/mtd"
cat "$r/ev/nanddump.out" >&2
EOF
    cat > "$root/usr/sbin/flash_erase" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/sbin/flash_erase}
echo "$*" >> "$r/ev/erase"
if [[ -e $r/ev/erase.hold ]]; then
    for i in $(seq 200); do
        [[ -e $r/ev/erase.go ]] && break
        sleep 0.1
    done
fi
if [[ $(< "$r/sys/devices/platform/jz-sfc.0/sfc_write_protect") != 0 ]]; then
    echo "flash_erase: error!: $1: MTD Erase failure"
    exit 1
fi
size=$(wc -c < "$1")
head -c "$size" /dev/zero | tr '\0' '\377' > "$1"
exit 0
EOF
    cat > "$root/usr/sbin/nandwrite" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/sbin/nandwrite}
echo "$*" >> "$r/ev/write"
n=$(wc -l < "$r/ev/write")
if [[ $(< "$r/sys/devices/platform/jz-sfc.0/sfc_write_protect") != 0 ]]; then
    echo "nandwrite: error: write failure"
    exit 1
fi
dd if="$3" of="$2" conv=notrunc status=none
if [[ $(sed -n "${n}p" "$r/ev/write.plan" 2> /dev/null) == corrupt ]]; then
    printf X | dd of="$2" bs=1 seek=1000 conv=notrunc status=none
elif [[ $(sed -n "${n}p" "$r/ev/write.plan" 2> /dev/null) == fail ]]; then
    printf X | dd of="$2" bs=1 seek=1000 conv=notrunc status=none
    echo "nandwrite: error: write failure"
    exit 1
fi
exit 0
EOF
    cat > "$root/usr/bin/funeos.sh" <<'EOF'
#!/bin/bash
r=$(readlink -f "$0")
r=${r%/usr/bin/funeos.sh}
echo "$*" >> "$r/ev/funeos.sh"
[[ -e $r/ev/player.pid && ! -e $r/ev/player.stays ]] && kill "$(cat "$r/ev/player.pid")"
exit 0
EOF
    fake_reboot > "$root/sbin/reboot"
    cat > "$root/fakebin/cat" <<'EOF'
#!/bin/bash
if [[ $# == 1 && $1 == */sfc_write_protect ]]; then
    v=$(< "$1")
    if [[ $v == 1 && -e ${1%/sys/*}/ev/wp.stuck ]]; then
        echo unprotected
    elif [[ $v == 1 || $v == protected ]]; then
        echo protected
    else
        echo unprotected
    fi
    exit 0
fi
exec "$FUNEOS_TEST_BUSYBOX" cat "$@"
EOF
    chmod 755 "$root/usr/sbin/nanddump" "$root/usr/sbin/flash_erase" "$root/usr/sbin/nandwrite" "$root/usr/bin/funeos.sh" \
        "$root/sbin/reboot" "$root/fakebin/cat"
    m0=$(md5sum < "$root/dev/mtd0")
    m1=$(md5sum < "$root/dev/mtd1")
    m2=$(md5sum < "$root/dev/mtd2")
    m3=$(md5sum < "$root/dev/mtd3")
}

kflash_run() {
    env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" PATH="$root/fakebin:$bbdir" \
        "$bbdir/busybox" sh "$kflash" "${1-$root/ev/new.img}" "${2-$kmd5}" > "$root/ev/out" 2>&1
    krc=$?
}

kflash_bg() {
    (env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_TEST_BUSYBOX="$bbdir/busybox" PATH="$root/fakebin:$bbdir" \
        "$bbdir/busybox" sh "$kflash" "$root/ev/new.img" "$kmd5" > "$root/ev/out" 2>&1; echo $? > "$root/ev/rc") &
}

ksaid() { grep -qF "ap80-kflash: $1" "$root/dev/kmsg" 2> /dev/null; }
kstill() {
    expect "mtd0 unchanged" eq "$(md5sum < "$root/dev/mtd0")" "$m0"
    expect "mtd1 unchanged" eq "$(md5sum < "$root/dev/mtd1")" "$m1"
    expect "mtd3 unchanged" eq "$(md5sum < "$root/dev/mtd3")" "$m3"
    expect "write protect on" eq "$(< "$wpf")" "${1:-protected}"
}
k310() { [[ $(head -c "$(stat -c %s "$kstock")" "$root/dev/mtd2" | md5sum) == "$(md5sum < "$kstock")" ]]; }
knew() { [[ $(head -c 1500000 "$root/dev/mtd2" | md5sum | cut -d ' ' -f 1) == "$kmd5" ]]; }

krefused() {
    expect "exit 1" eq "$krc" 1
    expect "kmsg: refused: $1" ksaid "refused: $1"
    expect "no erase" test ! -e "$root/ev/erase"
    expect "no write" test ! -e "$root/ev/write"
    expect "mtd2 unchanged" eq "$(md5sum < "$root/dev/mtd2")" "$m2"
    if [[ -e $root/ev/funeos.sh ]]; then
        expect "funeOS restarted after the refusal" eq "$(cat "$root/ev/funeos.sh")" "$(printf 'stop\nrestart')"
    fi
    kstill
}

kflash_touch() {
    sed -i "s|^dd if=\"\$3\" of=\"\$2\" conv=notrunc status=none\$|&\n[[ \$n == 1 ]] \&\& printf X \| dd of=\"\$r/dev/$1\" bs=1 seek=$2 conv=notrunc status=none|" \
        "$root/usr/sbin/nandwrite"
}

kflash_restored() {
    expect "exit 1" eq "$krc" 1
    expect "kmsg: $1" ksaid "failed: $1; the 3.10 kernel is back in mtd2"
    expect "the 3.10 kernel back in mtd2" k310
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "funeOS left stopped" eq "$(cat "$root/ev/funeos.sh")" stop
}

t_kflash_ok() {
    kflash_root kflash_ok
    kflash_run
    expect "exit 0" eq "$krc" 0
    expect "kmsg ok" ksaid "ok: mtd2 holds $kmd5"
    expect "funeOS stopped first" eq "$(cat "$root/ev/funeos.sh")" stop
    expect "one erase of the kernel partition" eq "$(cat "$root/ev/erase")" "$root/dev/mtd2 0 0"
    expect "one nandwrite -p" eq "$(cat "$root/ev/write")" "-p $root/dev/mtd2 $root/ev/new.img"
    expect "the new kernel in mtd2" knew
    expect "the dump holds the 3.10 kernel" eq "$(head -c "$(stat -c %s "$kstock")" "$root/data/funeos/dev/k310.dump" | md5sum)" "$(md5sum < "$kstock")"
    expect "dump is 4 MiB" eq "$(stat -c %s "$root/data/funeos/dev/k310.dump")" 4194304
    expect "volume 0" grep -q '"volume":0' "$root/data/funeos/state.json"
    expect "no reboot" test ! -e "$root/ev/reboot"
    expect "tmp cleaned" eq "$(ls "$root/tmp")" funeos-devlock
    kstill 1
    finish kflash_ok
}

t_kflash_nolock() {
    kflash_root kflash_nolock
    rmdir "$root/tmp/funeos-devlock"
    kflash_run
    krefused "no device lock"
    expect "funeOS left running" test ! -e "$root/ev/funeos.sh"
    finish kflash_nolock
}

t_kflash_nocable() {
    kflash_root kflash_nocable
    echo 0 > "$root/sys/class/power_supply/usb/online"
    kflash_run
    krefused "no cable"
    expect "funeOS left running" test ! -e "$root/ev/funeos.sh"
    finish kflash_nocable
}

t_kflash_ac() {
    kflash_root kflash_ac
    echo 0 > "$root/sys/class/power_supply/usb/online"
    echo 1 > "$root/sys/class/power_supply/ac/online"
    kflash_run
    expect "exit 0 on ac" eq "$krc" 0
    expect "new kernel" knew
    finish kflash_ac
}

t_kflash_player() {
    kflash_root kflash_player
    : > "$root/ev/player.stays"
    (exec -a "$root/usr/bin/funeos" sleep 60) &
    echo $! > "$root/ev/player.pid"
    kflash_run
    kill "$(cat "$root/ev/player.pid")" 2> /dev/null
    krefused "funeOS or its launcher still runs"
    finish kflash_player
}

t_kflash_player_stops() {
    kflash_root kflash_player_stops
    (exec -a "$root/usr/bin/funeos" sleep 60) &
    echo $! > "$root/ev/player.pid"
    kflash_run
    expect "exit 0 once funeOS stopped" eq "$krc" 0
    expect "new kernel" knew
    finish kflash_player_stops
}

t_kflash_s36() {
    local p
    kflash_root kflash_s36
    echo 'sleep 60' > "$root/etc/init.d/S36_funeos_logo"
    (exec -a sh bash "$root/etc/init.d/S36_funeos_logo" write) &
    p=$!
    kflash_run
    kill "$p" 2> /dev/null
    krefused "S36_funeos_logo write still runs"
    finish kflash_s36
}

t_kflash_two_kernels() {
    kflash_root kflash_two_kernels
    echo 'mtd6: 00600000 00020000 "kernel"' >> "$root/proc/mtd"
    kflash_run
    krefused "not exactly one kernel row"
    finish kflash_two_kernels
}

t_kflash_kernel_size() {
    kflash_root kflash_kernel_size
    sed -i 's/^mtd2: 00600000/mtd2: 00400000/' "$root/proc/mtd"
    kflash_run
    krefused "not exactly one kernel row"
    finish kflash_kernel_size
}

t_kflash_bad() {
    kflash_root kflash_bad
    sed -i 's/^Number of bad blocks: 0$/Number of bad blocks: 1/' "$root/ev/nanddump.out"
    kflash_run
    krefused "1 bad blocks in mtd2"
    finish kflash_bad
}

t_kflash_noecc() {
    kflash_root kflash_noecc
    echo "No ECC status information available" > "$root/ev/nanddump.out"
    kflash_run
    krefused "no bad block count for mtd2"
    finish kflash_noecc
}

t_kflash_nocard() {
    kflash_root kflash_nocard
    : > "$root/proc/mounts"
    kflash_run
    krefused "card check"
    expect "kmsg: card not mounted" ksaid "card not mounted"
    finish kflash_nocard
}

t_kflash_card_44() {
    kflash_root kflash_card_44
    kflash_iso "$root/mnt/sd_0/ap80.upt" "$root/ev/new.img" "$root/ev/system.ubi"
    kflash_run
    krefused "card check"
    expect "kmsg: not the 3.10 kernel" ksaid "UPDATE.TXT kernel md5 '$kmd5' is not the 3.10 kernel"
    finish kflash_card_44
}

t_kflash_card_kernel() {
    kflash_root kflash_card_kernel
    kflash_iso "$root/mnt/sd_0/ap80.upt" "$root/ev/new.img" "$root/ev/system.ubi" "$(md5sum < "$kstock" | cut -d ' ' -f 1)"
    kflash_run
    krefused "card check"
    expect "kmsg: UIMAGE.BIN differs" ksaid "UIMAGE.BIN md5 differs from UPDATE.TXT"
    finish kflash_card_kernel
}

t_kflash_card_rootfs() {
    kflash_root kflash_card_rootfs
    printf X | dd of="$root/mnt/sd_0/ap80.upt" bs=1 seek=$((19 * 2048 + 100)) conv=notrunc status=none
    kflash_run
    krefused "card check"
    expect "kmsg: SYSTEM.UBI differs" ksaid "SYSTEM.UBI md5 differs from UPDATE.TXT"
    finish kflash_card_rootfs
}

t_kflash_card_noiso() {
    kflash_root kflash_card_noiso
    head -c 100000 /dev/urandom > "$root/mnt/sd_0/ap80.upt"
    kflash_run
    krefused "card check"
    finish kflash_card_noiso
}

t_kflash_big() {
    kflash_root kflash_big
    head -c 4194305 /dev/zero > "$root/ev/big.img"
    kflash_run "$root/ev/big.img" "$(md5sum < "$root/ev/big.img" | cut -d ' ' -f 1)"
    krefused "image is 4194305 bytes"
    finish kflash_big
}

t_kflash_md5() {
    kflash_root kflash_md5
    kflash_run "$root/ev/new.img" 00000000000000000000000000000000
    krefused "image md5 is not"
    finish kflash_md5
}

t_kflash_magic() {
    kflash_root kflash_magic
    printf '\0\0\0\0' | dd of="$root/ev/new.img" conv=notrunc status=none
    kflash_run "$root/ev/new.img" "$(md5sum < "$root/ev/new.img" | cut -d ' ' -f 1)"
    krefused "image has no uImage magic"
    finish kflash_magic
}

t_kflash_not310() {
    kflash_root kflash_not310
    printf X | dd of="$root/dev/mtd2" bs=1 seek=500 conv=notrunc status=none
    m2=$(md5sum < "$root/dev/mtd2")
    kflash_run
    krefused "mtd2 does not hold the card's 3.10 kernel"
    finish kflash_not310
}

t_kflash_mac() {
    kflash_root kflash_mac
    sed -i 's/bt_mac=021122334455/bt_mac=021122334456/' "$root/proc/cmdline"
    kflash_run
    krefused "block 18 of mtd1 does not hold bt_mac"
    finish kflash_mac
}

t_kflash_wp_unprotected() {
    kflash_root kflash_wp_unprotected
    echo 0 > "$wpf"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg" ksaid "refused: sfc_write_protect does not read protected"
    expect "no erase" test ! -e "$root/ev/erase"
    expect "left as found" eq "$(< "$wpf")" 0
    finish kflash_wp_unprotected
}

t_kflash_erase_fail() {
    kflash_root kflash_erase_fail
    sed -i 's/^head -c "\$size"/echo "flash_erase: Skipping bad block at 0x00020000"; head -c "$size"/' "$root/usr/sbin/flash_erase"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg: restore" ksaid "failed: erase of mtd2, restoring the 3.10 kernel"
    expect "the restore erase fails too, recovery reboot" eq "$(cat "$root/ev/reboot")" recovery
    finish kflash_erase_fail
}

t_kflash_write_fail() {
    kflash_root kflash_write_fail
    echo fail > "$root/ev/write.plan"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg: restored" ksaid "failed: write of mtd2; the 3.10 kernel is back in mtd2"
    expect "the 3.10 kernel back in mtd2" k310
    expect "restore wrote the dump" eq "$(sed -n 2p "$root/ev/write")" "-p $root/dev/mtd2 $root/data/funeos/dev/k310.dump"
    expect "no reboot" test ! -e "$root/ev/reboot"
    kstill 1
    finish kflash_write_fail
}

t_kflash_readback() {
    kflash_root kflash_readback
    echo corrupt > "$root/ev/write.plan"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg: restored" ksaid "failed: readback of mtd2; the 3.10 kernel is back in mtd2"
    expect "the 3.10 kernel back in mtd2" k310
    kstill 1
    finish kflash_readback
}

t_kflash_restore_fail() {
    kflash_root kflash_restore_fail
    printf '%s\n' fail corrupt > "$root/ev/write.plan"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg: recovery" ksaid "failed: write of mtd2; restore of mtd2 did not read back, recovery reboot"
    expect "recovery signature then reboot" eq "$(cat "$root/ev/reboot")" recovery
    expect "write protect back" eq "$(< "$wpf")" 1
    finish kflash_restore_fail
}

t_kflash_recheck() {
    kflash_root kflash_recheck
    kflash_touch mtd3 9
    kflash_run
    kflash_restored "recovery changed"
    finish kflash_recheck
}

t_kflash_recheck_uboot() {
    kflash_root kflash_recheck_uboot
    kflash_touch mtd0 9
    kflash_run
    kflash_restored "uboot changed"
    finish kflash_recheck_uboot
}

t_kflash_recheck_logo() {
    kflash_root kflash_recheck_logo
    kflash_touch mtd1 $((2359296 + 100))
    kflash_run
    kflash_restored "logo block 18 changed"
    finish kflash_recheck_logo
}

t_kflash_rows() {
    kflash_root kflash_rows
    sed -i 's/^mtd1: 00280000 00020000 "logo"$/mtd1: 00080000 00020000 "uboot"/' "$root/proc/mtd"
    kflash_run
    krefused "no single uboot, recovery and logo rows in /proc/mtd"
    finish kflash_rows
}

t_kflash_wp_stuck() {
    kflash_root kflash_wp_stuck
    : > "$root/ev/wp.stuck"
    kflash_run
    expect "exit 1" eq "$krc" 1
    expect "kmsg: not protected" ksaid "$root/sys/bus/platform/devices/jz-sfc.0/sfc_write_protect does not read protected"
    expect "kmsg: failed" ksaid "failed: write protect did not come back"
    expect "no ok line" test -z "$(grep 'ap80-kflash: ok' "$root/dev/kmsg")"
    expect "the new kernel was written" knew
    expect "no reboot" test ! -e "$root/ev/reboot"
    finish kflash_wp_stuck
}

t_kflash_term() {
    local p
    kflash_root kflash_term
    : > "$root/ev/erase.hold"
    kflash_bg
    expect "erase started" until_true 20 test -s "$root/ev/erase"
    p=$(pgrep -f "sh $kflash $root/ev/new.img")
    expect "kflash runs" test -n "$p"
    kill -TERM $p 2> /dev/null
    : > "$root/ev/erase.go"
    expect "kflash ends" until_true 20 test -s "$root/ev/rc"
    expect "exit 1" eq "$(cat "$root/ev/rc")" 1
    expect "kmsg: TERM" ksaid "failed: TERM during the erase; the 3.10 kernel is back in mtd2"
    expect "the 3.10 kernel back in mtd2" k310
    expect "write protect back" eq "$(< "$wpf")" 1
    finish kflash_term
}

t_kflash_mtd_change() {
    kflash_root kflash_mtd_change
    : > "$root/ev/mtd.swap"
    kflash_run
    expect "exit 0" eq "$krc" 0
    expect "/proc/mtd changed after the read" grep -q 'mtd4: 04000000 00020000 "kernel"' "$root/proc/mtd"
    expect "erase on the first row" eq "$(cat "$root/ev/erase")" "$root/dev/mtd2 0 0"
    expect "write on the first row" eq "$(cat "$root/ev/write")" "-p $root/dev/mtd2 $root/ev/new.img"
    expect "mtd4 untouched" eq "$(stat -c %s "$root/dev/mtd4")" 0
    finish kflash_mtd_change
}

bl_root() {
    local f
    root=$base/$1
    rm -rf "$root"
    mkdir -p "$root"/{bin,dev,proc,etc,ev,tmp/funeos,usr/data/funeos,sys/class/backlight/backlight_pwm0}
    echo "ubi1:data /usr/data ubifs rw,relatime 0 0" > "$root/proc/mounts"
    echo "4.25 3.10" > "$root/proc/uptime"
    : > "$root/dev/fb0"
    echo fune > "$root/etc/logo.jpeg"
    cat > "$root/bin/cmd_jpeg_display" <<EOF
#!/bin/sh
echo "\$1" >> "$root/ev/show"
cat "$root/usr/data/funeos/bootlogo.pend" >> "$root/ev/pend.at" 2> /dev/null
n=\$(wc -l < "$root/ev/show")
rc=\$(sed -n "\${n}p" "$root/ev/rc.show" 2> /dev/null)
exit "\${rc:-0}"
EOF
    printf '#!/bin/sh\necho "$*" >> %s/ev/nanddump\necho theme:1\n' "$root" > "$root/bin/nanddump"
    printf '#!/bin/sh\n[ -e %s/ev/running ] || exit 1\necho 77\n' "$root" > "$root/bin/pidof"
    for f in cmd_jpeg_display nanddump pidof; do
        chmod 755 "$root/bin/$f"
    done
    fails=()
}

bl_run() {
    env -i HOME=/ FUNEOS_ROOT="$root" FUNEOS_BOOTLOGO_FB_SECS=1 PATH="$root/bin:$bbdir" "$bbdir/busybox" sh "$s11" "${1:-run}"
}

bl_pair() {
    echo picture > "$root/usr/data/funeos/bootlogo.jpg"
    md5sum < "$root/usr/data/funeos/bootlogo.jpg" | cut -d ' ' -f 1 > "$root/usr/data/funeos/bootlogo.md5"
}

bl_shows() { paste -sd ' ' "$root/ev/show" 2> /dev/null; }
bl_said() { grep -qxF "funeos-bootlogo: $1" "$root/dev/kmsg"; }
bl_pend() { cat "$root/usr/data/funeos/bootlogo.pend" 2> /dev/null || echo missing; }
bl_lit() { [[ $(cat "$root/sys/class/backlight/backlight_pwm0/brightness" 2> /dev/null) == 60 ]]; }

t_v1_bootlogo_default() {
    bl_root v1_bootlogo_default
    bl_run
    expect "rc 0" eq $? 0
    expect "fune shown" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "fb0 time" bl_said "fb0 4.25"
    expect "shown time" bl_said "shown fune 4.25"
    expect "backlight 60" bl_lit
    expect "no pend file" eq "$(bl_pend)" missing
    finish v1_bootlogo_default
}

t_v1_bootlogo_theme() {
    bl_root v1_bootlogo_theme
    bl_run
    expect "fune shown, not the theme logo" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "nanddump never called" test ! -e "$root/ev/nanddump"
    finish v1_bootlogo_theme
}

t_v1_bootlogo_pair() {
    bl_root v1_bootlogo_pair
    bl_pair
    bl_run
    expect "pair shown" eq "$(bl_shows)" "$root/usr/data/funeos/bootlogo.jpg"
    expect "pend raised to 1 before the show" eq "$(cat "$root/ev/pend.at")" 1
    expect "pend back to 0" eq "$(bl_pend)" 0
    expect "md5 kept" test -s "$root/usr/data/funeos/bootlogo.md5"
    expect "kmsg" bl_said "shown pair 4.25"
    expect "backlight 60" bl_lit
    finish v1_bootlogo_pair
}

t_v1_bootlogo_torn() {
    bl_root v1_bootlogo_torn
    bl_pair
    echo picture2 > "$root/usr/data/funeos/bootlogo.jpg"
    bl_run
    expect "md5 miss: fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "no pend file" eq "$(bl_pend)" missing
    rm "$root/ev/show"
    bl_pair
    rm "$root/usr/data/funeos/bootlogo.md5"
    bl_run
    expect "no md5: fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    finish v1_bootlogo_torn
}

t_v1_bootlogo_pend() {
    bl_root v1_bootlogo_pend
    bl_pair
    echo 1 > "$root/usr/data/funeos/bootlogo.pend"
    bl_run
    expect "count 1: pair shown" eq "$(bl_shows)" "$root/usr/data/funeos/bootlogo.jpg"
    expect "count 1: raised to 2 at the show" eq "$(cat "$root/ev/pend.at")" 2
    expect "count 1: back to 0" eq "$(bl_pend)" 0
    rm "$root/ev/show"
    echo 2 > "$root/usr/data/funeos/bootlogo.pend"
    bl_run
    expect "count 2: fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "count 2: md5 removed" test ! -e "$root/usr/data/funeos/bootlogo.md5"
    expect "count 2: jpg kept" test -e "$root/usr/data/funeos/bootlogo.jpg"
    expect "count 2: pend 0" eq "$(bl_pend)" 0
    expect "count 2: kmsg" bl_said "two boots ended showing the pair, fune"
    finish v1_bootlogo_pend
}

t_v1_bootlogo_fail() {
    bl_root v1_bootlogo_fail
    bl_pair
    echo 1 > "$root/ev/rc.show"
    bl_run
    expect "rc 0" eq $? 0
    expect "pair, then fune" eq "$(bl_shows)" "$root/usr/data/funeos/bootlogo.jpg $root/etc/logo.jpeg"
    expect "md5 removed" test ! -e "$root/usr/data/funeos/bootlogo.md5"
    expect "pend 0" eq "$(bl_pend)" 0
    expect "kmsg" bl_said "pair rc 1, fune"
    expect "shown fune" bl_said "shown fune 4.25"
    finish v1_bootlogo_fail
}

t_v1_bootlogo_nodata() {
    bl_root v1_bootlogo_nodata
    : > "$root/proc/mounts"
    rm -rf "$root/usr/data"
    mkdir -p "$root/usr/data"
    bl_run
    expect "unmounted: fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "unmounted: nothing created under /usr/data" eq "$(ls -A "$root/usr/data")" ""
    rm "$root/ev/show"
    mkdir -p "$root/usr/data/funeos"
    bl_pair
    echo "ubi1:data /usr/data/funeos ubifs rw 0 0" > "$root/proc/mounts"
    bl_run
    expect "a pair on the rootfs dir: fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    expect "a pair on the rootfs dir: no pend" eq "$(bl_pend)" missing
    finish v1_bootlogo_nodata
}

t_v1_bootlogo_nofb() {
    local t0 t1
    bl_root v1_bootlogo_nofb
    rm "$root/dev/fb0"
    t0=$(uptime_now)
    bl_run
    expect "rc 0" eq $? 0
    t1=$(uptime_now)
    expect "ends after the 1 s bound" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a >= 0.9 && b - a < 10)}'
    expect "kmsg" bl_said "no fb0 after 1 s"
    expect "no show" test ! -e "$root/ev/show"
    expect "backlight left" test ! -e "$root/sys/class/backlight/backlight_pwm0/brightness"
    finish v1_bootlogo_nofb
}

t_v1_bootlogo_start() {
    local t0 t1
    bl_root v1_bootlogo_start
    rm "$root/dev/fb0"
    t0=$(uptime_now)
    bl_run start
    expect "rc 0" eq $? 0
    t1=$(uptime_now)
    expect "start returns at once" awk -v a="$t0" -v b="$t1" 'BEGIN {exit !(b - a < 0.5)}'
    : > "$root/dev/fb0"
    expect "the background run shows fune" until_true 10 test -s "$root/ev/show"
    expect "fune" eq "$(bl_shows)" "$root/etc/logo.jpeg"
    finish v1_bootlogo_start
}

t_v1_bootlogo_devflag() {
    bl_root v1_bootlogo_devflag
    bl_pair
    mkdir -p "$root/usr/data/funeos/dev"
    : > "$root/usr/data/funeos/dev/nobootlogo"
    bl_run
    expect "no cmd_jpeg_display" test ! -e "$root/ev/show"
    expect "kmsg" bl_said "dev/nobootlogo, no logo"
    expect "no pend" eq "$(bl_pend)" missing
    expect "backlight left" test ! -e "$root/sys/class/backlight/backlight_pwm0/brightness"
    finish v1_bootlogo_devflag
}

t_v1_bootlogo_late() {
    bl_root v1_bootlogo_late
    bl_pair
    : > "$root/ev/running"
    bl_run
    expect "funeos process: no cmd_jpeg_display" test ! -e "$root/ev/show"
    expect "funeos process: kmsg" bl_said "funeos runs, no logo"
    expect "funeos process: no pend" eq "$(bl_pend)" missing
    rm "$root/ev/running"
    : > "$root/tmp/funeos/funeos.booted"
    bl_run
    expect "funeos.booted: no cmd_jpeg_display" test ! -e "$root/ev/show"
    expect "backlight left" test ! -e "$root/sys/class/backlight/backlight_pwm0/brightness"
    finish v1_bootlogo_late
}

tests=$(declare -F | awk '{print $3}' | grep '^t_' | sed 's/^t_//' | if [[ $fam == x1600 ]]; then grep '^v1_'; else grep -v '^v1_'; fi)
[[ $# -gt 0 ]] && tests="$*"
long="v1_card_fix v1_dreboot_wchan v1_dreboot_bound v1_kill_pend_dslow v1_kill_pend_usr1 v1_kill_pend_gone v1_dreboot_off
v1_dreboot v1_kill_pend_sig v1_kill_pend v1_dreboot_poweroff_term v1_dreboot_order v1_dreboot_nopetter v1_hang_d v1_crashnet"
tests=" "$(echo $tests)" "
order=
for t in $long; do
    [[ $tests == *" $t "* ]] && order+=" $t"
done
for t in $tests; do
    [[ " $order " == *" $t "* ]] || order+=" $t"
done
tests=$order
mkdir -p "$repo/bench/out"
base=$(mktemp -d "$repo/bench/out/launcher.XXXXXX") || exit 1
trap 'kill -9 $(in_root "$base") 2>/dev/null; pkill -9 -f "$base/" 2>/dev/null' EXIT
mkdir -p "$base/results" "$base/bin"
for f in "$bbdir"/*; do
    case ${f##*/} in
        sync | reboot | poweroff | halt) ;;
        *) ln -s "$bbdir/busybox" "$base/bin/${f##*/}" ;;
    esac
done
for f in sync reboot poweroff halt; do
    printf '#!/bin/sh\necho "%s $*" 2> /dev/null >> "$FUNEOS_ROOT/ev/host"\nexit 0\n' "$f" > "$base/bin/$f"
    chmod 755 "$base/bin/$f"
done
bbdir=$base/bin
"$repo/build/fwstate.py" test-key --seed funeos-fw-test-1 --out "$base/fwtest.pem" || exit 1
. "$repo/player/jobs.sh"
running=0
for t in $tests; do
    ("t_$t") > "$base/$t.log" 2>&1 &
    if ((++running >= jobs * 4)); then
        wait -n
        ((running--))
    fi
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
((fail == 0)) || { echo "launcher-test: roots and logs kept in $base"; exit 1; }
rm -rf "$base"
