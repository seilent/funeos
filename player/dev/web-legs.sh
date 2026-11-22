#!/usr/bin/env bash
set -euo pipefail
umask 077

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
boot=0 check=0 args=()
while (($#)); do
    case $1 in
        --boot) boot=1; shift ;;
        --check) check=1; shift ;;
        *) args+=("$1"); shift ;;
    esac
done
set -- "${args[@]}"
board=${1:-}
owner=${FUNEOS_DEVLOCK_OWNER:-web-legs}
nobt=${WEB_LEGS_NOBT:-}
lockcheck=${WEB_LEGS_LOCKCHECK:-}
lock=/tmp/funeos-devlock
user=webleg
usage="usage: WEB_LEGS_NOBT='ADDR ..' WEB_LEGS_LOCKCHECK=CMD|none [WEB_LEGS_HEADS=FILE] web-legs.sh BOARD [SERIAL] [--boot] [--check], BOARD a row of player/board/boards.txt with web peers (v1, r1, a105), CMD one executable run as CMD BOARD, no arguments of its own"
. "$here/boards.sh"

[[ -n $board ]] && board_facts "$board" || { echo "$usage" >&2; exit 2; }
board_facts "$board" "$(board_factspath)" || exit 1
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "web-legs.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
[[ $nobt =~ ^[0-9A-Fa-f:]+( [0-9A-Fa-f:]+)*$ ]] ||
    { echo "web-legs.sh: WEB_LEGS_NOBT names no phone address to keep out of companionPhone and btLastPhone" >&2; exit 2; }
[[ -n $lockcheck ]] ||
    { echo "web-legs.sh: WEB_LEGS_LOCKCHECK is not set: name the host lock check, one executable run as CMD BOARD, or none for the unit lock alone" >&2; exit 2; }
[[ $board_pick != - && $board_data != - ]] || { echo "web-legs.sh: the $board has no device pick" >&2; exit 2; }
peers=$("$repo/build/lib/trait.sh" "$board" kWebPeers) || exit 1
((peers > 0)) || { echo "web-legs.sh: the $board has no web peers (kWebPeers $peers)" >&2; exit 2; }
webid=$("$repo/build/lib/trait.sh" "$board" kWebId) || exit 1
[[ $webid =~ ^[1-9][0-9]*$ ]] || { echo "web-legs.sh: the $board has no web id (kWebId $webid)" >&2; exit 2; }
((boot == 0)) || [[ $board == v1 || $board == r1 ]] ||
    { echo "web-legs.sh: --boot reboots the v1 and r1 only (sync; reboot)" >&2; exit 2; }
claim="WEB_LEGS_LOCKCHECK=none, the unit lock alone"
if [[ $lockcheck != none ]]; then
    claim=$("$lockcheck" "$board" 2>&1) || { echo "web-legs.sh: $lockcheck $board refused the run: $claim" >&2; exit 75; }
fi
((check == 0)) || { echo "web-legs.sh: check $board: lock check $lockcheck: $claim"; exit 0; }
out=${FUNEOS_PLAYER_OUT:-$repo/$board_outdir}
bin=$out/$board_arch/funeos
helper=$out/$board_arch/funeos-web
[[ -f $bin ]] || { echo "web-legs.sh: no $bin: FUNEOS_WEB_HOOKS=1 BOARD=$board player/build.sh dev" >&2; exit 1; }
[[ -f $helper ]] || { echo "web-legs.sh: no $helper beside the dev build" >&2; exit 1; }
rc=0
grep -qaF 'FUNEOS_WEB_HOOKS 1' "$bin" || rc=$?
((rc != 1)) || { echo "web-legs.sh: $bin has no FUNEOS_WEB_HOOKS 1 marker: build it with FUNEOS_WEB_HOOKS=1" >&2; exit 1; }
((rc == 0)) || { echo "web-legs.sh: $bin not read, grep rc $rc" >&2; exit 1; }
tags=$(grep -aoE 'FUNEOS_VERSION [A-Za-z0-9._+-]+' "$bin" | sort -u) || true
[[ -n $tags && $tags != *$'\n'* ]] || { echo "web-legs.sh: $bin holds no single version tag: '${tags//$'\n'/, }'" >&2; exit 1; }
version=${tags#FUNEOS_VERSION }
[[ ! $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "web-legs.sh: $bin is the release version $version" >&2; exit 1; }
want=$(md5sum < "$bin" | cut -c1-32)
hwant=$(md5sum < "$helper" | cut -c1-32)
bin_kib=$((($(wc -c < "$bin") + 1023) / 1024))
helper_kib=$((($(wc -c < "$helper") + 1023) / 1024))
gl= glwant=
if [[ $board == a105 ]]; then
    gl=$out/$board_arch/funeos-gl
    [[ -f $gl ]] || { echo "web-legs.sh: no $gl beside the dev build" >&2; exit 1; }
    glwant=$(md5sum < "$gl" | cut -c1-32)
    helper_kib=$((helper_kib + ($(wc -c < "$gl") + 1023) / 1024))
fi
wifidebug=${WEB_LEGS_WIFIDEBUG:-0}
[[ $wifidebug == 0 || $wifidebug == 1 ]] || { echo "web-legs.sh: WEB_LEGS_WIFIDEBUG $wifidebug, want 0 or 1" >&2; exit 2; }
heads=${WEB_LEGS_HEADS:-}
[[ -z $heads || -r $heads ]] || { echo "web-legs.sh: WEB_LEGS_HEADS $heads is not a readable file" >&2; exit 2; }
gitdir=${FUNEOS_GIT_DIR:-$repo}
git -C "$gitdir" rev-parse --git-dir > /dev/null 2>&1 || gitdir=$HOME/pers/funeos
rec=${FUNEOS_WEB_LEGS_OUT:-$repo/bench/out/weblegs/$board-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$rec"
log=$rec/legs.txt
fb2png=${FUNEOS_FB2PNG:-$out/host/funeos-fb2png}

board_find "$board" "${2:-}" || exit 1
S=$board_unit
D=$board_data/funeos
V=$D/dev
W=$board_data/funeos-weblegs
T=/tmp/funeos
pw=$(python3 -c 'import secrets; print(secrets.token_urlsafe(18))')

say() {
    printf '%s %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "$log"
}

a() {
    timeout 60 adb -s "$S" "$@" < /dev/null
}

sh1() {
    a shell "umask 077; $1" | tr -d '\r'
}

client() {
    FUNEOS_WEB_PASSWORD=$pw python3 "$here/webclient.py" "$@"
}

back() {
    local i
    for ((i = 0; i < ${1:-90}; i++)); do
        [[ $(adb -s "$S" get-state < /dev/null 2> /dev/null) == device ]] && return 0
        sleep 1
    done
    return 1
}

bootid() {
    sh1 "cat /proc/sys/kernel/random/boot_id"
}

guard() {
    local b= o i
    for ((i = 0; i < 3; i++)); do
        b=$(bootid) || b=
        [[ -n $b ]] && break
        sleep 2
        back 30 || true
    done
    [[ -n $b ]] || { say "WEBLEG_STOP no boot_id read in 3 tries"; exit 1; }
    o=$(sh1 "cat $lock/owner 2> /dev/null; true") || o=
    [[ $b == "$b0" ]] || { rebooted; say "WEBLEG_STOP the unit rebooted (boot_id $b0 to ${b:-none})"; exit 1; }
    [[ $o == "$owner" ]] || { say "WEBLEG_STOP the device lock reads '$o', not $owner"; hold=1; exit 1; }
}

mkenv() {
    env="WEBLEG_DATA=$board_data WEBLEG_MOUNT=$board_mount WEBLEG_BOARD=$board WEBLEG_NOBT='$nobt' WEBLEG_OWNER=$owner WEBLEG_MADE=$made WEBLEG_WEBID=$webid"
}

rebooted() {
    ln_start=0
    b0=$(bootid) || b0=
    locked=0 made=0 shared=0
    take_quiet || { hold=1; say "WEBLEG_STOP the lock after the reboot is held by '$lo'"; exit 1; }
    locked=1
    mkenv
    arm
}

unit() {
    local v=$1 secs=$2 i last=
    shift 2
    inflight=$v
    inflight_s=$secs
    sh1 "cd $W && $env sh -c 'nohup setsid sh web-legs-unit.sh $v $* > $v.log 2>&1 < /dev/null &'; sleep 1" > /dev/null || true
    last=$(wait_end "$v" "$secs") || last=
    inflight=
    { sh1 "cat $W/$v.log 2> /dev/null; true" || true; } | sed "s/^/  $v: /" | tee -a "$log"
    urc=${last#WEBLEG_END $v rc }
    [[ $last == "WEBLEG_END $v rc 0" ]]
}

head_of() {
    local v=${1%-dirty} h
    [[ -n $v && $v != dev ]] || return 1
    git -C "$gitdir" rev-parse --verify -q "refs/tags/$v^{commit}" 2> /dev/null && return 0
    [[ $v =~ -g([0-9a-f]{7,40})$ || $v =~ \.([0-9a-f]{7,40})$ || $v =~ -([0-9a-f]{7,40})$ ]] || return 1
    h=${BASH_REMATCH[1]}
    git -C "$gitdir" rev-parse --verify -q "$h^{commit}" 2> /dev/null || echo "$h"
}

has_prune() {
    local v=$1 h=$2 l y
    if [[ -n $heads ]]; then
        while read -r l y; do
            [[ -n $v && $l == "$v" ]] || [[ $h =~ ^[0-9a-f]{7,40}$ && $l =~ ^[0-9a-f]{7,40}$ && ($l == "$h"* || $h == "$l"*) ]] ||
                continue
            [[ $y == yes ]] && return 0
            return 1
        done < "$heads"
        return 1
    fi
    [[ $h =~ ^[0-9a-f]{7,40}$ ]] || return 1
    git -C "$gitdir" merge-base --is-ancestor 21d08196e "$h" 2> /dev/null ||
        git -C "$gitdir" merge-base --is-ancestor 89f6becf1 "$h" 2> /dev/null
}

restore_done() {
    [[ $urc == 0 && $(sh1 "[ -e $W/save ] && echo held || echo gone") == gone ]]
}

wait_end() {
    local v=$1 secs=$2 i last=
    for ((i = 0; i < secs; i++)); do
        sleep 1
        back 30 || continue
        last=$(sh1 "tail -n 1 $W/$v.log 2> /dev/null; true") || last=
        [[ $last == "WEBLEG_END $v rc "* ]] && { echo "$last"; return 0; }
    done
    echo "$last"
    return 1
}

arm() {
    sh1 "cd $W && $env sh web-legs-unit.sh arm" > /dev/null
    say "dead man armed: restore on the unit after 300 s with no beat from this host"
}

deadman_off() {
    local i p
    [[ $(sh1 "[ -e $W/deadman.pid ] && echo yes || echo no") == no ]] && return 0
    p=$(sh1 "cat $W/deadman.pid") || return 1
    [[ $p =~ ^[0-9]+$ ]] || return 1
    sh1 "touch $W/deadman.stop" > /dev/null || return 1
    for ((i = 0; i < 15; i++)); do
        [[ $(sh1 "kill -0 $p 2> /dev/null && echo alive; true") != alive ]] && return 0
        sleep 1
    done
    return 1
}

beat_loop() {
    while kill -0 $$ 2> /dev/null; do
        sh1 "read -r u x < /proc/uptime; echo \${u%%.*} > $W/beat" > /dev/null 2>&1 || true
        sleep 20
    done
}

take_quiet() {
    lo=$(sh1 "mkdir $lock 2> /dev/null && echo $owner > $lock/owner && echo ok || cat $lock/owner 2> /dev/null; true")
    [[ $lo == ok ]] && { locked=1 made=1; return 0; }
    [[ -n ${FUNEOS_DEVLOCK_OWNER:-} && $lo == "$FUNEOS_DEVLOCK_OWNER" ]] || return 1
    [[ $(sh1 "[ -e $lock/busy ] && cat $lock/busy; true") == "" ]] || { lo="$lo with a busy mark"; return 1; }
    sh1 "echo $owner > $lock/busy" > /dev/null && shared=1
}

take() {
    take_quiet && return 0
    echo "web-legs.sh: device lock held by '$lo'" >&2
    exit 75
}

hook() {
    sh1 "cat /proc/uptime; printf '%s\n' '$1' > $V/web && kill -HUP \$(pidof funeos) && echo hooked"
}

loglines() {
    sh1 "wc -l < $T/funeos.log"
}

keep_wifi() {
    local n ctrl v drop='psk|passphrase|password|SET_NETWORK|ADD_NETWORK|network=|key_mgmt|PMK|PTK|GTK|hexdump'
    local mac='MACEVENT|connect failed event|during connecting|Connecting with|connect result|wlan|dhd|cfg80211|wl_'
    n=$(loglines) || n=0
    [[ $n =~ ^[0-9]+$ ]] || n=0
    ctrl=$(sh1 "sed -n 's/^ctrl_interface=//p' $D/wifi/wpa_supplicant.conf 2> /dev/null | tail -n 1; true") || ctrl=
    ctrl=${ctrl#DIR=}
    ctrl=${ctrl%% *}
    {
        echo "== every block below through grep -v -i -E '$drop'"
        echo "== $T/funeos.log since the dev start | grep -E 'funeos: (wifi|web)'"
        {
            ((n >= ln_start)) || sh1 "tail -n +$((ln_start + 1)) $T/funeos.log.1 2> /dev/null; true"
            sh1 "tail -n +$((n >= ln_start ? ln_start + 1 : 1)) $T/funeos.log 2> /dev/null; true"
        } | grep -E 'funeos: (wifi|web)'
        for v in status list_networks scan_results; do
            echo "== wpa_cli -p ${ctrl:-?} -i wlan0 $v"
            if [[ -z $ctrl ]]; then
                echo "no ctrl_interface line in $D/wifi/wpa_supplicant.conf"
            else
                sh1 "w=\$(command -v wpa_cli || echo /usr/sbin/wpa_cli); if [ ! -x \"\$w\" ]; then echo 'no wpa_cli'; elif [ ! -S $ctrl/wlan0 ]; then echo 'no socket $ctrl/wlan0'; else \"\$w\" -p $ctrl -i wlan0 $v 2>&1; fi; true"
            fi
        done
        if [[ -z $ctrl ]]; then
            echo "== wpa_supplicant.log"
            echo "no ctrl_interface line, no run dir"
        else
            echo "== tail -n 200 ${ctrl%/*}/wpa_supplicant.log$( ((wifidebug)) && echo ", log_level DEBUG from the page open")"
            sh1 "if [ -f ${ctrl%/*}/wpa_supplicant.log ]; then tail -n 200 ${ctrl%/*}/wpa_supplicant.log; else echo 'no ${ctrl%/*}/wpa_supplicant.log'; fi; true"
        fi
        echo "== dmesg | grep -E '$mac' | tail -n 120"
        sh1 "dmesg | grep -E '$mac' | tail -n 120; true"
    } | grep -v -i -E "$drop" > "$rec/wifi.log" || true
    ((wifidebug == 0)) || sh1 "cd $W && $env sh web-legs-unit.sh loglevel INFO 0" | tee -a "$log"
    say "wifi.log: $(grep -c 'funeos: ' "$rec/wifi.log") funeos: wifi and funeos: web lines since the dev start, wpa_cli status, list_networks and scan_results on ${ctrl:-no ctrl path}, the helper's wpa_supplicant.log tail and the join lines of dmesg in $rec/wifi.log, no line naming a psk, a passphrase, the conf or a key"
}

since() {
    sh1 "tail -n +$(($1 + 1)) $T/funeos.log 2> /dev/null; true"
}

helper_up() {
    local n=$1 i l
    for ((i = 0; i < 90; i++)); do
        l=$(since "$n" | grep -oE 'funeos: web helper [0-9]+ on [0-9.]+:80' | tail -n 1) || true
        [[ -n $l ]] && { hpid=${l#funeos: web helper }; hpid=${hpid%% *}; ip=${l##* on }; ip=${ip%:80}; return 0; }
        ((i != 15)) || { guard; say "no helper 15 s after open, hook open again: $(hook open | tr '\n' ' ')"; }
        sleep 1
    done
    return 1
}

open_page() {
    sleep 2
    dump "$1"
    [[ " $dstate " == *" overlay none "* && " $dstate " == *" screen on "* ]] ||
        { say "WEBLEG_STOP the open hook needs a page with no overlay and the screen on, the unit shows: $dstate"; exit 1; }
    ln0=$(loglines)
    guard
    say "hook open: $(hook open | tr '\n' ' ')"
    ((wifidebug == 0)) || sh1 "cd $W && $env sh web-legs-unit.sh loglevel DEBUG 15" | tee -a "$log"
    helper_up "$ln0" || return 1
    gl_check "$1"
}

gl_check() {
    local l
    [[ -n $gl ]] || return 0
    l=$(sh1 "tail -n +$((ln_start + 1)) $T/funeos.log 2> /dev/null | grep 'funeos: gl off' | tail -n 3; true") || l=
    [[ -z $l ]] || { say "WEBLEG_STOP $1: funeos: gl off since the dev start: ${l//$'\n'/;}"; exit 1; }
}

snap() {
    dstate=$(sh1 "rm -f $T/funeos.state; kill -USR1 \$(pidof funeos); i=0; while [ ! -s $T/funeos.state ] && [ \$i -lt 10 ]; do sleep 1; i=\$((i + 1)); done; cat $T/funeos.state") || dstate=
}

dump() {
    snap
    say "state $1: $dstate"
    a pull "$T/funeos.fb" "$rec/$1.fb" > /dev/null || { say "frame $1 not pulled"; return 0; }
    if [[ -x $fb2png ]]; then
        "$fb2png" "$board" "$rec/$1.fb" "$rec/$1.png" && rm -f "${rec:?}/$1.fb" && say "frame $1: $rec/$1.png"
    else
        say "frame $1: $rec/$1.fb (no $fb2png for a png)"
    fi
}

pairing() {
    local v=$1 ans=$2 o=$3 i j code title="set up login"
    shift 3
    guard
    say "hook press pair: $(hook 'press pair' | tr '\n' ' ')"
    client "$v" "$ip" "$@" > "$o" 2>&1 &
    client_pid=$!
    for ((i = 0; i < 30; i++)); do
        grep -q '^sas ' "$o" && break
        kill -0 "$client_pid" 2> /dev/null || break
        sleep 1
    done
    grep -q '^hello .* web account yes$' "$o" && title="reset login"
    code=$(sed -n 's/^sas //p' "$o")
    if [[ -n $code ]]; then
        for ((i = 0; i < 20; i++)); do
            snap
            [[ " $dstate " == *" overlay dialog "* ]] && break
            sleep 1
        done
        sleep 2
        dump "webpair-$ans"
        for ((i = 0; i < 2; i++)); do
            guard
            say "hook press $ans on '$title $code': $(hook "press $ans" | tr '\n' ' ')"
            for ((j = 0; j < 10; j++)); do
                kill -0 "$client_pid" 2> /dev/null || break 2
                grep -q '^paired ' "$o" && break 2
                sleep 1
            done
        done
    fi
    rc=0
    wait "$client_pid" || rc=$?
    client_pid=
    pout=$(cat "$o")
    sed "s/^/  $v: /" <<< "$pout" | tee -a "$log"
    rm -f "${o:?}"
    sh1 "rm -f $V/web" > /dev/null
}

uids() {
    sh1 "cd $W && $env sh web-legs-unit.sh uids"
}

reap() {
    sh1 "cd $W && $env sh web-legs-unit.sh reap; echo rc \$?" | sed 's/^/  reap: /' | tee -a "$log"
}

locked=0 made=0 shared=0 saved=0 restored=0 hold=0 client_pid= beat_pid= dstate= pout= inflight= inflight_s=0
lo= urc= ln0=0 ln_start=0 b0= env=
cleanup() {
    local rc=$?
    trap '' HUP INT TERM
    [[ -z $client_pid ]] || kill "$client_pid" 2> /dev/null || true
    if ((saved && !restored && !hold)) && back 60; then
        [[ -z $inflight ]] || wait_end "$inflight" "$inflight_s" > /dev/null || say "the unit's $inflight did not end"
        deadman_off || say "dead man not confirmed stopped"
        unit restore 240 || say "restore rc ${urc:-none}"
        restore_done && restored=1
    fi
    [[ -z $beat_pid ]] || kill "$beat_pid" 2> /dev/null || true
    if ((saved && !restored)); then
        dm="no dead man is armed"
        back 30 && arm > /dev/null 2>&1 && dm="a dead man is armed again and restores 300 s after the last beat"
        say "WEBLEG_URGENT not restored: the save and the lock stay on the unit, $dm; restore by hand with: adb -s $S shell \"cd $W && $env sh web-legs-unit.sh restore\""
    else
        if ((saved)) && back 30; then
            deadman_off && sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null || say "left to undo: adb -s $S shell \"[ -e $W/save ] || rm -rf $W\""
        fi
        if ((locked && !hold)) && back 30; then
            if ((made)); then
                [[ $(sh1 "[ \"\$(cat $lock/owner 2> /dev/null)\" = $owner ] && rm -rf $lock && echo ok; true") == ok ]] ||
                    say "left to undo: adb -s $S shell 'rm -rf $lock'"
            elif ((shared)); then
                sh1 "[ \"\$(cat $lock/busy 2> /dev/null)\" = $owner ] && rm -f $lock/busy; true" > /dev/null || true
            fi
        fi
    fi
    say "web-legs.sh $board end rc $rc, record $log"
}
"$here/mapkeep.sh" --store > /dev/null ||
    { say "WEBLEG_STOP no map store made: set FUNEOS_MAPS or write the store dir as the first line of ~/.config/funeos/maps"; exit 1; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

take
locked=1
mkenv
b0=$(bootid)
say "web-legs.sh $board unit $S binary $bin md5 $want version $version, helper $helper md5 $hwant${gl:+, gl helper $gl md5 $glwant}"
say "lock check $lockcheck $board: $claim"
say "WEBLEG_NOTE the helper runs as the dev helper $V/funeos-web chrooted in the dev root $V/webroot (only an empty web/manifest), not the image's /usr/libexec/funeos-web in /usr/share/funeos; the production root check (/usr/share/funeos), the launcher's uid 1061 sweep, the web passwd and group lines and the web dir install need an image built from this stack and are not checked here"
say "WEBLEG_NOTE at the end the unit is left as found (funeOS started only if it ran, companion untouched) when no WEB_LEGS_NOBT phone matched; on a companionPhone match the V1 and R1 are left restored with funeOS stopped and the A105 restarts with companion=off left in settings.ini (WEBLEG_LEFT names it)"
[[ $board != r1 ]] || say "WEBLEG_NOTE the R1 stops and starts the player about 4 times in this run; no adbd wedge recorder runs, an adb that does not come back stops the leg and the unit's dead man restores"
[[ $(sh1 "[ -d $T ] && echo ok; true") == ok ]] || { say "WEBLEG_STOP no $T: the image is older than the dev binary's run dir"; exit 1; }
[[ $(sh1 "grep -q ' $board_mount ' /proc/mounts && echo ok; true") == ok ]] || { say "WEBLEG_STOP $board_mount is not mounted"; exit 1; }
[[ $(sh1 "[ -e $W ] && echo held; true") != held ]] ||
    { say "WEBLEG_STOP $W is there from an earlier run: if it holds a save, restore it with: adb -s $S shell \"cd $W && $env sh web-legs-unit.sh restore\"; then remove $W"; exit 1; }

mix=$(sh1 "[ -f $V/trustmix ] && [ ! -L $V/trustmix ] && echo yes; true")
cls=$(sh1 "cat /etc/funeos/trust 2> /dev/null; true")
if [[ -n $cls ]]; then
    bcls=$(python3 "$here/../sig/keys.py" --trust "$repo/build/sign" "$bin") || bcls=none
    ucls=$cls
else
    a pull /usr/bin/funeos "$rec/image-funeos" > /dev/null && [[ -s $rec/image-funeos ]] ||
        { say "WEBLEG_STOP /usr/bin/funeos not pulled to compare its test keys"; exit 1; }
    ucls=$(python3 "$here/../sig/keys.py" --points "$repo/build/sign" "$rec/image-funeos") || exit 1
    bcls=$(python3 "$here/../sig/keys.py" --points "$repo/build/sign" "$bin") || exit 1
    rm -f "${rec:?}/image-funeos"
fi
[[ ($bcls == "$ucls" && $bcls != mixed) || $mix == yes ]] ||
    { say "WEBLEG_STOP $bin is a $bcls build on a $ucls unit; $V/trustmix allows the mix"; exit 1; }
"$here/mapkeep.sh" --class push "$out/$board_arch"

sh1 "mkdir -m 700 $W" > /dev/null
a push "$here/web-legs-unit.sh" "$W/web-legs-unit.sh" > /dev/null
bt=$(sh1 "cd $W && $env sh web-legs-unit.sh btcheck; echo rc \$?")
say "${bt//$'\n'/; }"
[[ $bt == *"rc 0" ]] || { sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null; say "WEBLEG_STOP the Bluetooth check refuses the run"; exit 5; }
iv=$(sh1 "cd $W && $env sh web-legs-unit.sh imagever") || iv=
ih=$(head_of "$iv") || ih=
bh=$(head_of "$version") || bh=
exempt=0
has_prune "$iv" "$ih" && has_prune "$version" "$bh" && exempt=1
say "dev binary prune rule: image start ${iv:-unknown} (${ih:-no head}), dev build $version (${bh:-no head}), checked by ${heads:-git in $gitdir}: the dev binary counts $( ((exempt)) && echo free || echo used)"
beat_loop &
beat_pid=$!
saved=1
if ! unit save 180 "$bin_kib" "$helper_kib" "$exempt"; then
    case $urc in
        3) saved=0; say "WEBLEG_STOP a save is there from an earlier run" ;;
        4) saved=0; say "WEBLEG_STOP not enough room on $board_data" ;;
        5) say "WEBLEG_STOP the Bluetooth check after the stop refuses the run" ;;
        *) say "WEBLEG_STOP save failed rc ${urc:-none}" ;;
    esac
    ((saved)) || { sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null || true; }
    [[ $urc == 5 ]] && exit 5
    exit 1
fi
guard
a push "$bin" "$V/funeos.tmp" > /dev/null
a push "$helper" "$V/funeos-web.tmp" > /dev/null
have=$(sh1 "md5sum $V/funeos.tmp" | cut -c1-32)
[[ $have == "$want" ]] || { say "WEBLEG_STOP pushed md5 $have, local $want"; exit 1; }
have=$(sh1 "md5sum $V/funeos-web.tmp" | cut -c1-32)
[[ $have == "$hwant" ]] || { say "WEBLEG_STOP pushed helper md5 $have, local $hwant"; exit 1; }
if [[ -n $gl ]]; then
    a push "$gl" "$V/funeos-gl.tmp" > /dev/null
    have=$(sh1 "md5sum $V/funeos-gl.tmp" | cut -c1-32)
    [[ $have == "$glwant" ]] || { say "WEBLEG_STOP pushed gl helper md5 $have, local $glwant"; exit 1; }
fi
guard
ln_start=$(loglines) || ln_start=0
[[ $ln_start =~ ^[0-9]+$ ]] || ln_start=0
unit start 120 || { say "WEBLEG_STOP start failed"; exit 1; }
gl_check after-start

if ((boot)); then
    say "sync; reboot"
    a shell 'sync; reboot' > /dev/null 2>&1 || true
    for ((i = 0; i < 60; i++)); do
        [[ $(adb -s "$S" get-state < /dev/null 2> /dev/null) == device ]] || break
        sleep 1
    done
    back 180 || { hold=1; say "WEBLEG_STOP no adb 180 s after the reboot, the save stays on the unit"; exit 1; }
    [[ $(bootid) != "$b0" ]] || { say "WEBLEG_STOP boot_id unchanged, no reboot"; exit 1; }
    rebooted
    for ((i = 0; i < 120; i++)); do
        [[ $(sh1 "[ -e $T/funeos.late ] && pidof funeos > /dev/null && echo ok; true") == ok ]] && break
        sleep 1
    done
    say "booted: uptime $(sh1 'cat /proc/uptime'), player $(sh1 "readlink /proc/\$(pidof funeos)/exe; true")"
fi

say "kernel random lines: $(sh1 "dmesg | grep -iE 'random|crng|nonblocking pool' | tr '\n' ';'; true")"
if ! open_page before-open; then
    dump open-no-helper
    keep_wifi
    say "WEBLEG_STOP no web helper 90 s after open (the unit joins only networks saved from the card's wifi.txt); lease [$(sh1 "cat /run/funeos-wifi/lease 2> /dev/null | tr '\n' ' '; true")], last lines: $(tail -n 8 "$rec/wifi.log" | tr '\n' ';')"
    exit 1
fi
say "helper $hpid on $ip; lease: $(sh1 "cat /run/funeos-wifi/lease 2> /dev/null | tr '\n' ' '; true")"
sh1 "rm -f $V/web" > /dev/null
dump open
hl=$(sh1 "cd $W && $env sh web-legs-unit.sh helper $hpid")
sed 's/^/  helper: /' <<< "$hl" | tee -a "$log"
wroot=$(sh1 "readlink -f $V/webroot")
wexe=$(sh1 "readlink -f $V/funeos-web")
grep -qx "root $wroot" <<< "$hl" && say "WEBLEG_OK root $wroot (the dev root)" || say "WEBLEG_BAD root: $(grep '^root' <<< "$hl"), want $wroot"
grep -qx "exe $wexe" <<< "$hl" && say "WEBLEG_OK exe $wexe (the dev helper)" || say "WEBLEG_BAD exe: $(grep '^exe' <<< "$hl"), want $wexe"
grep -qE '^Uid:\s+1061\s+1061\s+1061\s+1061$' <<< "$hl" && grep -qE '^Gid:\s+1061\s+1061\s+1061\s+1061$' <<< "$hl" &&
    grep -qE '^Groups:\s*$' <<< "$hl" && grep -qE '^CapEff:\s+0+$' <<< "$hl" &&
    { grep -qE '^NoNewPrivs:\s+1$' <<< "$hl" || ! grep -q '^NoNewPrivs:' <<< "$hl"; } &&
    say "WEBLEG_OK ids 1061, no groups, no caps, NoNewPrivs $(grep -q '^NoNewPrivs:' <<< "$hl" && echo 1 || echo "not in status (a 4.4 kernel has no such field; spawn sets it and fails at 117 otherwise)")" ||
    say "WEBLEG_BAD ids: $(grep -E '^(Uid|Gid|Groups|CapEff|NoNewPrivs):' <<< "$hl" | tr '\n' ';')"
grep -qE '^limits Max processes\s+1\s+1\s' <<< "$hl" && grep -qE '^limits Max address space\s+16777216\s+16777216\s' <<< "$hl" &&
    say "WEBLEG_OK limits nproc 1, as 16 MiB" || say "WEBLEG_BAD limits: $(grep -E 'processes|address space' <<< "$hl" | tr '\n' ';')"
fds=$(grep '^fd ' <<< "$hl" | grep -vx "fd 5 $wroot" | grep -E " ($board_data|/data|$board_mount)" || true)
grep -qx "fd 5 $wroot" <<< "$hl" && say "WEBLEG_NOTE fd 5 is the helper's own web root, opened O_CLOEXEC after the exec by web/srv/main.cpp inside its chroot; the spawn passes fds 0 to 4 only"
[[ -z $fds ]] && say "WEBLEG_OK no fd under $board_data, /data or $board_mount" || say "WEBLEG_BAD fds: ${fds//$'\n'/;}"

g=$(client get "$ip" / 2>&1) || true
sed 's/^/  get: /' <<< "$g" | tee -a "$log"
grep -q '^HEAD / HTTP/1.1 404 ' <<< "$g" && grep -q '^GET / HTTP/1.1 404 ' <<< "$g" &&
    say "WEBLEG_OK HEAD and GET / answer 404 (the empty manifest)" || say "WEBLEG_BAD HEAD and GET / did not both answer 404"
pairing account ok "$rec/account.out" --user "$user" --label web-legs
((rc == 0)) || { say "WEBLEG_STOP account rc $rc"; exit 1; }

rc=0
client login "$ip" --user "$user" --label web-legs-2 2>&1 | sed 's/^/  login: /' | tee -a "$log" || rc=$?
((rc == 0)) || { say "WEBLEG_STOP login rc $rc"; exit 1; }
rc=0
client state "$ip" --user "$user" --label web-legs-3 > "$rec/state.txt" 2>&1 || rc=$?
say "state: rc $rc, $(grep -c '^STATE ' "$rec/state.txt" || true) fields in $rec/state.txt"
((rc == 0)) || { sed 's/^/  state: /' "$rec/state.txt" | tee -a "$log"; say "WEBLEG_STOP state rc $rc"; exit 1; }

guard
say "hook close: $(hook close | tr '\n' ' ')"
t0=$(date +%s%N) freed=
while (($(date +%s%N) - t0 < 5000000000)); do
    l=$(sh1 "grep -c ':0050 00000000:0000 0A' /proc/net/tcp; true") || l=
    [[ $l == 0 ]] && { freed=$((($(date +%s%N) - t0) / 1000000)); break; }
    sleep 0.25
done
rc=0
client get "$ip" / --wait 1 > /dev/null 2>&1 || rc=$?
sh1 "rm -f $V/web" > /dev/null
say "after close: client get rc $rc (3 refused, 1 no answer), $(sh1 "cd $W && $env sh web-legs-unit.sh wifi")"
if [[ -n $freed ]] && ((freed <= 3000)); then
    say "WEBLEG_OK no port 80 listener in /proc/net/tcp ${freed} ms after the close hook"
else
    say "WEBLEG_BAD port 80 listener in /proc/net/tcp ${freed:+until ${freed} ms}${freed:-still 5 s} after the close hook: $(sh1 "grep ':0050 ' /proc/net/tcp | tr '\n' ';'; true")"
fi
u=$(uids)
[[ -z $u ]] && say "WEBLEG_OK no uid 1061 process after close" || { say "WEBLEG_BAD uid 1061 after close: ${u//$'\n'/;}"; reap; }

open_page before-second-open || { keep_wifi; say "WEBLEG_STOP no web helper 90 s after the second open"; exit 1; }
sh1 "rm -f $V/web" > /dev/null
pairing pair cancel "$rec/refused.out" --label web-legs-refused
((rc == 1)) && grep -q 'refused' <<< "$pout" && say "WEBLEG_OK press cancel refuses the pairing" ||
    say "WEBLEG_BAD press cancel: client rc $rc"
say "helper $hpid on $ip, uid 1061: $(uids | tr '\n' ';')"
guard
p0=$(sh1 "pidof funeos")
[[ $p0 =~ ^[0-9]+$ ]] || { say "WEBLEG_STOP pidof funeos '$p0', want one pid"; exit 1; }
ln0=$(loglines)
u=$(sh1 "kill -9 $p0; sleep 2; cd $W && $env sh web-legs-unit.sh uids")
[[ -z $u ]] && say "WEBLEG_OK no uid 1061 process 2 s after kill -9 of $p0" || { say "WEBLEG_BAD uid 1061 after kill -9: ${u//$'\n'/;}"; reap; }
p1=
for ((i = 0; i < 30; i++)); do
    p1=$(sh1 "pidof funeos; true")
    [[ -n $p1 && $p1 != "$p0" ]] && break
    sleep 1
done
say "player after the kill: [$p1]; launcher lines: $(since "$ln0" | grep -E 'funeos.sh\[[0-9]+\]' | tail -n 3 | tr '\n' ';')"
sh1 "cat $D/crash.log 2> /dev/null; true" > "$rec/crash.log" || true
say "crash.log after the kill: $(wc -l < "$rec/crash.log") lines in $rec/crash.log, the restore puts the saved one back"

guard
deadman_off || say "dead man not confirmed stopped before the restore"
unit restore 240 || say "WEBLEG_BAD restore rc ${urc:-none}"
restore_done && restored=1
((restored)) || { say "WEBLEG_STOP restore incomplete"; exit 1; }
say "WEBLEG_DONE $board"
